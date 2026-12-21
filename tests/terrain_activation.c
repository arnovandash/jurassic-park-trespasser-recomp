#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ddraw/d3d_translate.h"
#include "guest_abi.h"
#include "jpt_game_version.h"
#include "jpt_level_session.h"
#include "jpt_wtd.h"
#include "terrain_native.h"

uint32_t g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_ebp, g_esp;
ptrdiff_t g_mem_base;
static recomp_func_t s_terrain_texture;
static const int s_terrain_memory = 1;
static int failures;
#define LIFT_HOOK(va) void lift_hook_##va(void);
#include "lift_hook_list.h"
#undef LIFT_HOOK
#define CHECK(ok) do { if (!(ok)) { ++failures; fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #ok); } } while (0)
#include "terrain_guest_fixture.h"

int guest_readable(uint32_t address, uint32_t size) {
    return address >= ST_BASE && address < ST_BASE + ST_SIZE && size <= ST_BASE + ST_SIZE - address;
}

int guest_override_install(uint32_t address, recomp_func_t replacement, recomp_func_t* original) {
    if (address != GVA(0x0049FB30)) return 0;
    s_terrain_texture = replacement;
    *original = st_texture_lifted;
    return 1;
}

static void check_keyed_mips(void) {
    const uint8_t rgba[] = {0,0,255,0, 0,0,255,255, 255,0,0,255, 0,0,255,0};
    terrain_native_texture_t texture = {rgba, 2, 2, 1};
    terrain_native_triangle_t tri = {{0, 8, 0}, {0, 0, 8}, {0, 1, 0}, {0, 0, 1}, 0};
    terrain_native_source_t source = {&texture, 1, UINT32_MAX, &tri, 1};
    jpt_wtd_info_t mapping = {0};
    mapping.quad_size = 8;
    mapping.world_w = mapping.world_h = 8;
    mapping.quad_to_world[0] = mapping.quad_to_world[2] = 1;
    mapping.world_to_quad[0] = mapping.world_to_quad[2] = 1;
    terrain_native_t* native = terrain_native_open(&source, &mapping, 1);
    const jpt_terrain_materials_t* m = terrain_native_view(native);
    CHECK(m && m->materials && m->material_side > 1);
    if (m && m->materials) {
        const uint32_t* mip = m->materials;
        for (unsigned w = m->material_side; w > 1; w >>= 1) {
            CHECK(!mip[0] && mip[w - 1] == 0xFF0000FFu && mip[w * (w - 1)] == 0xFFFF0000u && !mip[w * w - 1]);
            mip += w * w;
        }
        CHECK(*mip == 0x80400040u);
    }
    terrain_native_close(native);
}

static tf_readback_fn read_frame;
static void* target;
static uint8_t pixels[320 * 240 * 4], beach_pixels[sizeof pixels];
static unsigned loads, draws, expected_triangles, expected_materials;
static uint32_t serial;
static uint32_t reference[128 * 128];
static float patch_x, patch_y;
static int check_patch, point_sampling;
static const jpt_terrain_materials_t* patch_materials;
static unsigned red;
static tf_recreate_fn recreate_target;
static unsigned route_mesh, route_fans;
static int route_active, refuse_mesh, no_clip_distance;
static const jpt_render_vertex_t* secondary;
static const float (*secondary_xy)[2];
static unsigned secondary_count;
static uint8_t composite[sizeof pixels];
static uint32_t slope_reference[64 * 64];
static uint8_t lone[sizeof pixels];
static unsigned redraws, refused_redraws;
static int refuse_redraw;
static const jpt_terrain_mesh_t* route_surface;
static jpt_terrain_draw_t route_draw;
static jpt_terrain_draw_t clipped[64];
static unsigned clipped_count;
static jpt_terrain_draw_t restored[16];
static unsigned restored_count;
static int refuse_restore;
static int check_lighting;
static const jpt_terrain_materials_t* light_map;

static int scene_lights(uint32_t texture, jpt_lit_lights_t* lights, float* diffuse, float gamma[514]) {
    (void)texture;
    if (!check_lighting) return 0;
    memset(lights, 0, sizeof *lights);
    lights->ambient = .25f;
    lights->count = 1;
    lights->light[0].towards[2] = .999f;
    lights->light[0].strength = .8f;
    *diffuse = 1;
    gamma[0] = 0;
    gamma[1] = 256;
    for (unsigned i = 0; i < 512; ++i) gamma[i + 2] = (float)i / 256;
    return 1;
}

static void world_loaded(const char* path, const jpt_groff_t* world, const uint8_t* bytes, size_t size) {
    (void)bytes;
    (void)size;
    ++loads;
    stable_terrain_world_loaded(path, world);
    if (loads <= 2) {
        const int beach = loads == 1;
        const float x0 = beach ? -2816.0f : -1024.0f, y0 = beach ? -1792.0f : -512.0f;
        const float x = beach ? -1914.0f : 394.0f, y = beach ? -853.0f : 387.0f;
        terrain_materials_t* m = terrain_materials_open(path, world, x0, y0, 2048, 2048);
        patch_x = 4 * (x - x0);
        patch_y = 4 * (y - y0);
        CHECK(m && terrain_materials_render(m, x - 65 / 40.0f, y - 63.25f / 40, 3.2f, 3.2f, 128, reference)
                   == (int)expected_materials);
        if (!beach) CHECK(terrain_materials_render(m, -874, 754, 2, 2, 64, slope_reference) == (int)expected_materials);
        terrain_materials_close(m);
    }
}

static int draw_fan(uint32_t device, const jpt_terrain_mesh_t* mesh, jpt_terrain_draw_t* draw) {
    const jpt_terrain_materials_t* m = draw->materials;
    if (check_lighting) {
        light_map = m;
        return m != NULL;
    }
    if (route_active) {
        CHECK(device == ST_DEVICE && mesh && m && !draw->page && serial == draw->serial);
        if (draw->keep_depth) {
            CHECK(!draw->fan && restored_count < sizeof restored / sizeof *restored);
            if (refuse_restore || draw->fan || restored_count >= sizeof restored / sizeof *restored) return 0;
            restored[restored_count++] = *draw;
            return 1;
        }
        if (!draw->fan && draw->clip_count) {
            if (secondary && refuse_redraw) {
                ++refused_redraws;
                return 0;
            }
            CHECK(secondary && clipped_count < sizeof clipped / sizeof *clipped);
            if (!secondary || clipped_count >= sizeof clipped / sizeof *clipped) return 0;
            clipped[clipped_count++] = *draw;
            return 1;
        }
        if (draw->fan) {
            if (secondary && refuse_redraw) {
                ++refused_redraws;
                return 0;
            }
            if (secondary) {
                const int prior = failures;
                CHECK(draw->count == secondary_count && draw->materials == route_draw.materials);
                if (failures) return 0;
                for (unsigned i = 0; i < secondary_count; ++i) {
                    const jpt_render_vertex_t* v = draw->fan + i;
                    CHECK(!memcmp(v, secondary + i, offsetof(jpt_render_vertex_t, tu)));
                    CHECK(fabsf(v->tu - secondary_xy[i][0]) < .001f && fabsf(v->tv - secondary_xy[i][1]) < .001f);
                }
                ++redraws;
                if (refuse_mesh || no_clip_distance) return 1;
                jpt_terrain_draw_t surface = route_draw, overlay = *draw;
                const int drawn = read_frame(target, mesh, &surface, &overlay, composite);
                CHECK(drawn == 1);
                if (!drawn || failures > prior) return 0;
                unsigned error = 0, samples = 0, channel_error[3] = {0, 0, 0};
                for (unsigned y = 0; y < 240; ++y)
                    for (unsigned x = 0; x < 320; ++x) {
                        const float sx = x + 1536.0f, sy = y + 240.0f;
                        unsigned inside = 0;
                        for (unsigned i = 0; i < secondary_count; ++i) {
                            const jpt_render_vertex_t* a = secondary + i;
                            const jpt_render_vertex_t* b = secondary + (i + 1) % secondary_count;
                            const float dx = b->sx - a->sx, dy = b->sy - a->sy;
                            inside += dy * (sx - a->sx) - dx * (sy - a->sy) > 2 * hypotf(dx, dy);
                        }
                        if (inside != secondary_count) continue;
                        const unsigned at = 4 * (320 * y + x);
                        for (unsigned c = 0; c < 3; ++c) {
                            const unsigned e = (unsigned)abs(composite[at+c] - pixels[at+c]);
                            error += e;
                            channel_error[c] += e;
                        }
                        ++samples;
                    }
                if (!(samples > 100 && error <= 3 * samples))
                    fprintf(stderr, "terrain composite: %u samples, error %u (%u/%u/%u), limit %u\n", samples, error,
                            channel_error[0], channel_error[1], channel_error[2], 3 * samples);
                CHECK(samples > 100 && error <= 3 * samples);
                return 1;
            }
            ++route_fans;
            CHECK((refuse_mesh || no_clip_distance) && draw->count == 3);
            return 1;
        }
        ++route_mesh;
        route_surface = mesh;
        route_draw = *draw;
        patch_materials = m;
        CHECK(!draw->first && draw->count == st_mesh.index_count && mesh->index_count == draw->count);
        CHECK(draw->uv[0] == 1 && draw->uv[1] == 0 && draw->uv[2] == 1 && draw->uv[3] == 0);
        CHECK(!memcmp(draw->transform, st_m, sizeof st_m) && draw->fog_slot < vertex_shade_fog.count);
        if (refuse_mesh || failures) return 0;
        const int result = read_frame(target, mesh, draw, NULL, pixels);
        no_clip_distance = result == TF_NO_CLIP_DISTANCE;
        CHECK(no_clip_distance || (result == 1 && *m->uploaded == m->revision));
        return result == 1;
    }
    CHECK(device == ST_DEVICE && mesh && draw->fan && draw->count == 4 && !draw->page);
    CHECK(m && m->map && m->indices && m->bin_side && m->index_rows && m->light && m->affine && m->materials && m->base && m->uploaded);
    if (failures) return 0;
    CHECK(m->serial == mesh->serial && m->serial == draw->serial);
    CHECK(m->serial && (draws ? serial == m->serial : serial != m->serial));
    CHECK(m->side == 2048 && m->cell == 4 && m->triangles >= expected_triangles && m->triangles <= 16384);
    CHECK(m->material_slices == expected_materials && m->material_levels > 1 && m->base_levels > 1);
    CHECK(m->light_rows[0] == 0 && m->light_rows[31] == 1 && m->light[0] == 255);
    if (failures) return 0;
    if (!draws) {
        unsigned covered = 0;
        CHECK(!*m->uploaded && !m->light[1]);
        unsigned many = 0, clear = 0;
        uint8_t used[16384] = {0};
        uint32_t end = 0;
        for (unsigned y = 0; y < m->bin_side; ++y) {
            const uint32_t* row = m->map + y * (m->bin_side + 1);
            if (row[0] != end) return 0;
            for (unsigned x = 0; x < m->bin_side; ++x) {
                end = row[x + 1];
                if (end < row[x] || end > m->index_rows * 1024u) return 0;
                if (end > row[x]) ++covered;
                if (end > row[x] + 2) ++many;
                for (uint32_t k = row[x]; k < end; ++k) {
                    const uint32_t id = m->indices[k];
                    if (id >= m->triangles || (k > row[x] && id <= m->indices[k - 1])) return 0;
                    const float slice = m->affine[16u * id + 6u];
                    if (!(slice >= 0 && slice < (float)m->material_slices && floorf(slice) == slice)) return 0;
                    used[id] = 1;
                }
            }
        }
        unsigned active = 0;
        for (unsigned i = 0; i < m->triangles; ++i) active += used[i];
        CHECK(many > 0 && active > 0);
        CHECK(m->triangles == (expected_materials == 79 ? 5190u : 11380u));
        CHECK(active == (expected_materials == 79 ? 5082u : 11217u));
        size_t texels = 0;
        for (unsigned w = m->material_side; w; w >>= 1) texels += (size_t)w * w;
        for (size_t i = 0; i < texels * m->material_slices; ++i) {
            const uint32_t c = m->materials[i], a = c >> 24;
            if (a == 0) ++clear;
            if ((c & 255) > a || ((c >> 8) & 255) > a || ((c >> 16) & 255) > a) return 0;
        }
        CHECK(clear > 0 && m->material_side == 256);
        CHECK(covered > 0);
    }
    if (check_patch) {
        patch_materials = m;
        for (unsigned k = 0; k < 4; ++k) {
            const jpt_render_vertex_t* v = draw->fan + k;
            CHECK(fabsf(v->tu - patch_x) == 24 && fabsf(v->tv - patch_y) == 24);
        }
    }
    if (failures || !read_frame(target, mesh, draw, NULL, pixels)) return 0;
    CHECK(*m->uploaded == m->revision);
    serial = m->serial;
    ++draws;
    return !failures;
}

static uint64_t ground_frame(const st_region_t* root, int validation) {
    const float side = (float)st_mesh.nodes[0].size;
    const float q[4][2] = {{0, 0}, {side, 0}, {side, side}, {0, side}};
    const unsigned before = draws;
    st_camera_for(&st_mesh.nodes[0]);
    st_m[0] = 2.0f / side;
    st_m[5] = -1.5f / side;
    st_m[9] = -2.0f;
    st_m[11] = 1.5f;
    st_transform(1);
    st_declare(root);
    const uint32_t polygon = st_polygon_at(q, 4, 0, root);
    const st_result_t batch = st_batch(&polygon, 1);
    stable_terrain_stats_t stats;
    stable_terrain_stats(&stats);
    CHECK(stats.ready && !stats.refused && !stats.draw_failures);
    CHECK(stats.nodes_drawn == draws && stats.polygons_replaced == draws);
    if (validation) {
        CHECK(batch.guest == 1 && !batch.skipped && draws == before);
        return 0;
    }
    CHECK(!batch.guest && batch.skipped == 1 && draws == before + 1);
    uint8_t seen[1 << 15] = {0};
    unsigned covered = 0, colours = 0;
    uint64_t sum = 0;
    for (size_t i = 0; i < sizeof pixels; i += 4) {
        const uint8_t* p = pixels + i;
        const unsigned key = (p[0] >> 3) << 10 | (p[1] >> 3) << 5 | (p[2] >> 3);
        if (!seen[key]) seen[key] = 1, ++colours;
        if (p[0] || p[1] || p[2]) ++covered;
        sum += (unsigned)p[0] + p[1] + p[2];
    }
    CHECK(covered > 320u * 240u / 8u);
    if (draws == 1) CHECK(colours > 32);
    return sum;
}

static void patch_frame(const st_region_t* root, unsigned step, int slope) {
    const float x = patch_x, y = patch_y;
    const float q[4][2] = {{x - 24, y - 24}, {x + 24, y - 24}, {x + 24, y + 24}, {x - 24, y + 24}};
    st_camera_for(&st_mesh.nodes[0]);
    const float dz = slope ? 1.0f / 64 : 0;
    const float pan = (float)step;
    st_m[1] = dz;
    st_m[10] -= x * dz;
    st_m[0] = 1.0f / 16 - pan * dz / 32;
    st_m[5] = 1.0f / 16;
    st_m[9] = -1 - x * st_m[0] - pan / 16.0f;
    st_m[11] = .75f - y / 16;
    st_transform(1);
    st_region_t page = *root;
    page.uv[1] += pan * .25f;
    st_declare(&page);
    const uint32_t polygon = st_polygon_at(q, 4, step, root);
    check_patch = 1;
    const st_result_t batch = st_batch(&polygon, 1);
    check_patch = 0;
    CHECK(batch.skipped == 1 && !batch.guest);
}

static int patch_contains(const float* triangle, double x, double y) {
    const float* p = triangle + 8;
    for (int i = 0; i < 6; i += 2) {
        const int j = (i + 2) % 6;
        const double dx = (double)p[j] - p[i], dy = (double)p[j + 1] - p[i + 1];
        const double edge = dx * (y - p[i + 1]) - dy * (x - p[i]);
        if (edge < 0 || (edge == 0 && (dy < 0 || (dy == 0 && dx < 0)))) return 0;
    }
    return 1;
}

/* The magnified retail fixtures use binary keys at level zero and a fully lit ground. */
static uint32_t patch_point_colour(const jpt_terrain_materials_t* m, double x, double y, uint32_t* id) {
    const double bin_width = (double)m->cell * m->side / m->bin_side;
    const double bin_x = (x - m->min_x) / bin_width, bin_y = (y - m->min_y) / bin_width;
    if (!(bin_x >= 0 && bin_x < m->bin_side && bin_y >= 0 && bin_y < m->bin_side)) return 0;
    const unsigned bx = (unsigned)bin_x, by = (unsigned)bin_y;
    const uint32_t* range = m->map + by * (m->bin_side + 1) + bx;
    const unsigned side = m->material_side;
    const size_t stride = d3dt_mip_chain_texels(side, side, m->material_levels);
    for (uint32_t k = range[0]; k < range[1]; ++k) {
        const float* t = m->affine + 16u * m->indices[k];
        if (!patch_contains(t, x, y)) continue;
        const double u = t[0] * x + t[1] * y + t[2], v = t[3] * x + t[4] * y + t[5];
        const unsigned col = (unsigned)((u - floor(u)) * side), row = (unsigned)((v - floor(v)) * side);
        const uint32_t colour = m->materials[(size_t)t[6] * stride + (size_t)row * side + col];
        if (colour >> 24) {
            *id = m->indices[k];
            return colour;
        }
    }
    return 0;
}

/* The same composition over every triangle, independent of the grid's bins. */
static uint32_t brute_point_colour(const jpt_terrain_materials_t* m, double x, double y, uint32_t* id) {
    const unsigned side = m->material_side;
    const size_t stride = d3dt_mip_chain_texels(side, side, m->material_levels);
    for (uint32_t t = 0; t < m->triangles; ++t) {
        const float* a = m->affine + 16u * t;
        if (a[6] < 0 || !patch_contains(a, x, y)) continue;
        const double u = a[0] * x + a[1] * y + a[2], v = a[3] * x + a[4] * y + a[5];
        const unsigned col = (unsigned)((u - floor(u)) * side), row = (unsigned)((v - floor(v)) * side);
        const uint32_t colour = m->materials[(size_t)a[6] * stride + (size_t)row * side + col];
        if (colour >> 24) {
            *id = t;
            return colour;
        }
    }
    return 0;
}

/* An axis marked as one tile must keep all three corners inside it; a level has both kinds of axis. */
static void check_material_tiles(const jpt_terrain_materials_t* m) {
    unsigned single = 0, repeating = 0, outside = 0;
    for (uint32_t t = 0; t < m->triangles; ++t) {
        const float* a = m->affine + 16u * t;
        if (a[6] < 0) continue;
        for (unsigned axis = 0; axis < 2; ++axis) {
            if (!((unsigned)a[7] & (1u << axis))) {
                ++repeating;
                continue;
            }
            ++single;
            const float* uv = a + 3u * axis;
            for (unsigned k = 0; k < 3; ++k) {
                const double at = uv[0] * a[8 + 2 * k] + uv[1] * a[9 + 2 * k] + uv[2];
                if (at < a[14 + axis] - .01 || at > a[14 + axis] + 1.01) ++outside;
            }
        }
    }
    CHECK(single > 0 && repeating > 0 && outside == 0);
}

/* Every triangle's bin lists must hold it, and the bins must compose exactly what every triangle composes. */
static void check_material_grid(const jpt_terrain_materials_t* m) {
    check_material_tiles(m);
    const double width = (double)m->cell * m->side / m->bin_side;
    unsigned listed = 0, missing = 0, probes = 0;
    uint32_t seed = 0x9E3779B9u;
    CHECK(m && m->map && m->indices && m->affine && m->bin_side && m->triangles);
    if (!m || !m->map || !m->indices || !m->affine || !m->bin_side || !m->triangles) return;
    for (uint32_t t = 0; t < m->triangles; ++t) {
        const float* a = m->affine + 16u * t;
        const double xs[3] = { a[8], a[10], a[12] }, ys[3] = { a[9], a[11], a[13] };
        const double x0 = fmin(xs[0], fmin(xs[1], xs[2])), x1 = fmax(xs[0], fmax(xs[1], xs[2]));
        const double y0 = fmin(ys[0], fmin(ys[1], ys[2])), y1 = fmax(ys[0], fmax(ys[1], ys[2]));
        int bx0, bx1, by0, by1;
        if (a[6] < 0 || x1 <= m->min_x || y1 <= m->min_y ||
            x0 >= (double)m->min_x + m->cell * m->side || y0 >= (double)m->min_y + m->cell * m->side)
            continue;
        bx0 = (int)floor((x0 - m->min_x) / width);
        bx1 = (int)floor((x1 - m->min_x) / width);
        by0 = (int)floor((y0 - m->min_y) / width);
        by1 = (int)floor((y1 - m->min_y) / width);
        if (bx0 < 0) bx0 = 0;
        if (by0 < 0) by0 = 0;
        if (bx1 >= (int)m->bin_side) bx1 = (int)m->bin_side - 1;
        if (by1 >= (int)m->bin_side) by1 = (int)m->bin_side - 1;
        for (int by = by0; by <= by1; ++by)
            for (int bx = bx0; bx <= bx1; ++bx) {
                const uint32_t* range = m->map + (uint32_t)by * (m->bin_side + 1u) + (uint32_t)bx;
                int found = 0;
                for (uint32_t k = range[0]; k < range[1] && !found; ++k) found = m->indices[k] == t;
                if (!found) ++missing;
                ++listed;
            }
    }
    CHECK(!missing);
    for (unsigned i = 0; i < 64; ++i) {
        double x, y;
        uint32_t map_id = UINT32_MAX, brute_id = UINT32_MAX;
        uint32_t a, b;
        seed = seed * 1664525u + 1013904223u;
        x = m->min_x + (double)(seed >> 8) / 16777216.0 * m->cell * m->side;
        seed = seed * 1664525u + 1013904223u;
        y = m->min_y + (double)(seed >> 8) / 16777216.0 * m->cell * m->side;
        if ((i & 3u) == 0) {
            const double edge = m->min_x + floor((x - m->min_x) / width) * width;
            x = edge + (i & 4u ? 1e-3 : -1e-3);
        }
        if ((i & 3u) == 1) {
            const double edge = m->min_y + floor((y - m->min_y) / width) * width;
            y = edge + (i & 4u ? 1e-3 : -1e-3);
        }
        a = patch_point_colour(m, x, y, &map_id);
        b = brute_point_colour(m, x, y, &brute_id);
        if (!a && !b) continue;
        CHECK(map_id == brute_id && a == b);
        ++probes;
    }
    CHECK(listed > 0 && probes > 32);
}

static uint32_t patch_rgb(const uint8_t* p) {
    return ((uint32_t)p[red] << 16) | ((uint32_t)p[1] << 8) | p[2 - red];
}

#define PATCH_EDGE_TOL 0.02
#define PATCH_TEXEL_TOL 0.02
#define PATCH_INTERIOR_TOL 2

static void patch_world_at(int slope, double pan, double px, double py, double* wx, double* wy) {
    const double dz = slope ? 1.0 / 64.0 : 0.0;
    const double m0 = 1.0 / 16.0 - pan * dz / 32.0;
    const double sx = (px - 0.5 - st_proj[1]) / st_proj[0];
    const double sy = (py - 0.25 - st_proj[3]) / st_proj[2];
    const double dx = (1.0 + pan / 16.0 + 2.0 * sx) / (m0 - sx * dz);
    *wx = patch_x + dx;
    *wy = patch_y + 16.0 * (sy * (2.0 + dz * dx) - 0.75);
}

static int patch_boundary_mask(const jpt_terrain_materials_t* m, double wx, double wy) {
    const unsigned side = m->material_side;
    double min_edge = 1e9, min_texel = 1.0;
    if (!isfinite(wx) || !isfinite(wy)) return 0;
    for (uint32_t ti = 0; ti < m->triangles; ++ti) {
        const float* t = m->affine + 16u * ti;
        if (!(t[6] >= 0.0f)) continue;
        double edge = 1e9;
        for (int i = 0; i < 3; ++i) {
            const int j = (i + 1) % 3;
            const double dx = t[8 + 2 * j] - t[8 + 2 * i], dy = t[9 + 2 * j] - t[9 + 2 * i];
            const double len = hypot(dx, dy);
            const double e = fabs(dx * (wy - t[9 + 2 * i]) - dy * (wx - t[8 + 2 * i])) / (len > 1e-9 ? len : 1.0);
            if (e < edge) edge = e;
        }
        if (edge < min_edge) min_edge = edge;
        if (!patch_contains(t, wx, wy)) continue;
        const double u = (t[0] * wx + t[1] * wy + t[2]) * side;
        const double v = (t[3] * wx + t[4] * wy + t[5]) * side;
        const double fu = u - floor(u), fv = v - floor(v);
        const double td = fmin(fmin(fu, 1.0 - fu), fmin(fv, 1.0 - fv));
        if (td < min_texel) min_texel = td;
    }
    if (min_edge <= PATCH_EDGE_TOL) return 1;
    if (min_texel <= PATCH_TEXEL_TOL) return 2;
    return 0;
}

static void compare_patch(const st_region_t* root) {
    /* Rounded quadrant means from the game-rotation material render at the same pixel centres. */
    static const int retail[2][4][3] = {
        {{139,127,101}, {67,57,40}, {95,82,60}, {74,59,39}},
        {{71,50,29}, {62,42,24}, {58,44,32}, {53,41,32}}
    };
    static uint8_t still[sizeof pixels];
    for (int slope = 0; slope <= 1; ++slope) {
        patch_frame(root, 0, slope);
        if (failures) return;
        memcpy(still, pixels, sizeof pixels);
        if (!slope && loads == 2 && recreate_target) {
            CHECK(recreate_target(target));
            if (failures) return;
            patch_frame(root, 0, slope);
            CHECK(!memcmp(still, pixels, sizeof pixels));
        }
        patch_frame(root, 1, slope);
        if (failures) return;
        int mean[4][3] = {{0}};
        unsigned seams[2][3] = {{0}};
        unsigned error = 0, blue = 0, holes = 0, edge_changes = 0, texel_changes = 0, interior_changes = 0;
        unsigned coordinate_errors = 0;
        unsigned detail = 0, reference_detail = 0;
        for (unsigned y = 0; y < 128; ++y) {
            for (unsigned x = 0; x < 128; ++x) {
                const unsigned i = y * 128 + x, at = ((y + 56) * 320 + x + 96) * 4;
                const uint8_t* p = still + at;
                const uint8_t* moved = pixels + at - 40;
                const uint32_t c = reference[i];
                const int r = p[red], g = p[1], b = p[2 - red];
                if ((!(r || g || b) || !(moved[0] || moved[1] || moved[2])) && (c & 0xFFFFFFu)) ++holes;
                int channel_diff = 0;
                for (int c2 = 0; c2 < 3; ++c2) {
                    const int dc = abs((int)p[c2] - (int)moved[c2]);
                    if (dc > channel_diff) channel_diff = dc;
                }
                if (channel_diff > PATCH_INTERIOR_TOL) {
                    double wx0 = 0, wy0 = 0, wx1 = 0, wy1 = 0;
                    patch_world_at(slope, 0.0, (double)x + 96.0, (double)y + 56.0, &wx0, &wy0);
                    patch_world_at(slope, 1.0, (double)x + 86.0, (double)y + 56.0, &wx1, &wy1);
                    if (!isfinite(wx0) || !isfinite(wy0) || !isfinite(wx1) || !isfinite(wy1) ||
                        fabs(wx0 - wx1) > 1e-4 || fabs(wy0 - wy1) > 1e-4 || !patch_materials) {
                        ++coordinate_errors;
                    } else {
                        const int a = patch_boundary_mask(patch_materials, wx0, wy0);
                        const int b2 = patch_boundary_mask(patch_materials, wx1, wy1);
                        if (!a || !b2) ++interior_changes;
                        else if (a == 1) ++edge_changes;
                        else ++texel_changes;
                    }
                }
                if (x) {
                    detail += (unsigned)abs(g - p[-3]);
                    reference_detail += slope ? (unsigned)abs(moved[1] - moved[-3]) :
                        (unsigned)abs((int)((c >> 8) & 255) - (int)((reference[i - 1] >> 8) & 255));
                }
                if (slope) continue;
                const unsigned block = (y / 64) * 2 + x / 64;
                mean[block][0] += r;
                mean[block][1] += g;
                mean[block][2] += b;
                error += (unsigned)(abs(r - (int)((c >> 16) & 255)) + abs(g - (int)((c >> 8) & 255)) +
                                    abs(b - (int)(c & 255)));
                if (b > r + 64 && b > g + 64 && (int)(c & 255) <= (int)((c >> 8) & 255) + 32) ++blue;
                for (unsigned axis = 0; axis < 2; ++axis) {
                    const unsigned pos = axis ? y : x;
                    if (pos % 40 != 25) continue;
                    const unsigned stride = axis ? 320 : 1;
                    const int prev = (int)((reference[i - (axis ? 128 : 1)] >> 8) & 255);
                    if (abs(g - *(p + 1 - stride * 4)) > 40 + abs((int)((c >> 8) & 255) - prev))
                        ++seams[axis][pos / 40];
                }
            }
        }
        CHECK(!holes && !interior_changes && !coordinate_errors);
        CHECK(reference_detail && detail * 3 > reference_detail);
        if (slope) CHECK(reference_detail * 3 > detail);
        if (!slope) {
            for (unsigned block = 0; block < 4; ++block)
                for (unsigned k = 0; k < 3; ++k)
                    CHECK(abs(mean[block][k] - retail[loads - 1][block][k] * 4096) <= 6 * 4096);
            for (unsigned axis = 0; axis < 2; ++axis)
                for (unsigned edge = 0; edge < 3; ++edge) CHECK(seams[axis][edge] < 8);
            CHECK(!blue && error < 128u * 128u * 3u * 12u);
        }
        if (failures)
            fprintf(stderr,
                    "terrain patch %.0f %.0f slope %d: error %u blue %u holes %u edge %u texel %u interior %u "
                    "coordinate %u detail %u/%u\n",
                    patch_x, patch_y, slope, error, blue, holes, edge_changes, texel_changes, interior_changes,
                    coordinate_errors, detail, reference_detail);
    }
}

static void route_camera(float out[12], unsigned pose) {
    const double dx = -1024 + 976.95 - pose * 7.59 / 77, dy = -512 - 810.05 + pose * 11.14 / 77;
    const float matrix[12] = {-.195f, .15625f, 0, -.15625f, -.195f, 0, 0, 0, -.0028285521548241377f / 8,
        (float)(-.78 * dx - .625 * dy), (float)(.625 * dx - .78 * dy), (float)(-34.81 - pose * .84 / 77)};
    memcpy(out, matrix, sizeof matrix);
}

static void route_clip(void) {
    jpt_terrain_draw_t d = route_draw;
    route_camera(d.transform, 0);
    for (int i = 0; i < 12; i += 3) {
        const float y = d.transform[i + 1], z = d.transform[i + 2];
        d.transform[i + 1] = .96f * y - .28f * z;
        d.transform[i + 2] = .28f * y + .96f * z;
    }
    /* Put the ray at (1280,1430) in the readback centre. One corner is behind the eye. */
    d.projection[1] += 416;
    d.projection[3] -= 1070;
    d.count = 3;
    for (d.first = 0; d.first < route_surface->index_count; d.first += 3) {
        unsigned mask = 0;
        for (unsigned i = 0; i < 3; ++i) {
            const float* p = route_surface->points + 3 * route_surface->indices[d.first + i];
            if (p[0] == 184 && p[1] == 5288) mask |= 1;
            if (p[0] == 192 && p[1] == 5280) mask |= 2;
            if (p[0] == 192 && p[1] == 5288) mask |= 4;
        }
        if (mask != 7) continue;
        CHECK(read_frame(target, route_surface, &d, NULL, pixels) == 1);
        CHECK(patch_rgb(pixels + 4 * (120 * 320 + 160)) != patch_rgb(pixels + 4 * (10 * 320 + 10)));
        return;
    }
    CHECK(d.first < route_surface->index_count);
}

static double clip_value(const float plane[3], const double camera[3]) {
    return plane[0] * camera[0] + plane[1] * camera[2] + plane[2] * camera[1];
}

static void mesh_camera(const jpt_terrain_draw_t* d, const float* q, double out[3]) {
    const float* m = d->transform;
    out[0] = (double)m[0] * q[0] + (double)m[3] * q[1] + (double)m[6] * q[2] + m[9];
    out[1] = (double)m[1] * q[0] + (double)m[4] * q[1] + (double)m[7] * q[2] + m[10];
    out[2] = (double)m[2] * q[0] + (double)m[5] * q[1] + (double)m[8] * q[2] + m[11];
}

/* The ray through a legacy pixel at depth 1. */
static void pixel_camera(const jpt_terrain_draw_t* d, double sx, double sy, double out[3]) {
    out[0] = (sx - d->offset[0] - d->projection[1]) / d->projection[0];
    out[1] = 1;
    out[2] = (sy - d->offset[1] - d->projection[3]) / d->projection[2];
}

/* The smallest signed distance in legacy pixels from the redrawn fan's edges, positive inside. */
static double fan_inside(double sx, double sy) {
    double area = 0, nearest = INFINITY;
    for (unsigned i = 0; i < secondary_count; ++i) {
        const jpt_render_vertex_t *a = secondary + i, *b = secondary + (i + 1) % secondary_count;
        area += (double)a->sx * b->sy - (double)b->sx * a->sy;
    }
    for (unsigned i = 0; i < secondary_count; ++i) {
        const jpt_render_vertex_t *a = secondary + i, *b = secondary + (i + 1) % secondary_count;
        const double dx = (double)b->sx - a->sx, dy = (double)b->sy - a->sy;
        const double distance = (area > 0 ? 1 : -1) * (dx * (sy - a->sy) - dy * (sx - a->sx)) / hypot(dx, dy);
        if (distance < nearest) nearest = distance;
    }
    return nearest;
}

/* A redraw drawn from the mesh: the frame's own surface clipped to the fan with the fan's depth bias. It covers every
 * mesh triangle that can reach inside the fan, repaints the ground there exactly, and paints nothing outside it. */
static void check_clipped_redraw(int needs_outside) {
    const jpt_terrain_draw_t* d = clipped;
    const jpt_terrain_mesh_t* mesh = route_surface;
    const int prior = failures;
    uint32_t total = 0;
    CHECK(clipped_count >= 1 && mesh && secondary && secondary_count >= 3 && secondary_count <= 6);
    if (failures > prior) return;
    for (unsigned k = 0; k < clipped_count; ++k) {
        const jpt_terrain_draw_t* c = clipped + k;
        CHECK(!c->fan && !c->page && c->materials == route_draw.materials && c->serial == route_draw.serial);
        CHECK(!memcmp(c->transform, route_draw.transform, sizeof c->transform) &&
              !memcmp(c->projection, route_draw.projection, sizeof c->projection) &&
              c->offset[0] == route_draw.offset[0] && c->offset[1] == route_draw.offset[1]);
        CHECK(c->fog_slot == route_draw.fog_slot && c->depth_cap == route_draw.depth_cap &&
              c->near_y == route_draw.near_y && c->far_y == route_draw.far_y);
        CHECK(c->uv[0] == 1 && c->uv[1] == 0 && c->uv[2] == 1 && c->uv[3] == 0);
        CHECK(c->clip_count == d->clip_count && !memcmp(c->clip, d->clip, sizeof c->clip) && c->depth_scale == d->depth_scale);
        CHECK(c->count && c->count % 3u == 0 && c->first % 3u == 0 && (uint64_t)c->first + c->count <= mesh->index_count);
        if (k) CHECK(c->first >= clipped[k - 1].first + clipped[k - 1].count);
        total += c->count;
    }
    CHECK(d->clip_count == secondary_count && fabs(d->depth_scale - 1.0025) < 1e-5);
    if (failures > prior) return;
    /* Each plane holds its edge: kept a pixel inside, cut a pixel outside. */
    for (unsigned i = 0; i < secondary_count; ++i) {
        const jpt_render_vertex_t *a = secondary + i, *b = secondary + (i + 1) % secondary_count;
        const double mx = .5 * ((double)a->sx + b->sx), my = .5 * ((double)a->sy + b->sy);
        const double length = hypot((double)b->sx - a->sx, (double)b->sy - a->sy);
        double nx = -((double)b->sy - a->sy) / length, ny = ((double)b->sx - a->sx) / length, in[3], out[3];
        if (fan_inside(mx + nx, my + ny) < 0) {
            nx = -nx;
            ny = -ny;
        }
        pixel_camera(d, mx + nx, my + ny, in);
        pixel_camera(d, mx - nx, my - ny, out);
        unsigned holds = 0;
        for (unsigned p = 0; p < d->clip_count; ++p)
            if (clip_value(d->clip[p], in) > 0 && clip_value(d->clip[p], out) < 0) ++holds;
        CHECK(holds == 1);
    }
    /* No triangle that reaches inside the planes is left out of the drawn ranges. */
    unsigned kept = 0, missing = 0;
    for (uint32_t t = 0; t + 2 < mesh->index_count; t += 3) {
        double c[3][3];
        for (unsigned v = 0; v < 3; ++v) mesh_camera(d, mesh->points + 3u * mesh->indices[t + v], c[v]);
        int outside = (c[0][1] < d->near_y && c[1][1] < d->near_y && c[2][1] < d->near_y) ||
                      (c[0][1] > d->far_y && c[1][1] > d->far_y && c[2][1] > d->far_y);
        for (unsigned p = 0; p < d->clip_count && !outside; ++p)
            outside = clip_value(d->clip[p], c[0]) < 0 && clip_value(d->clip[p], c[1]) < 0 && clip_value(d->clip[p], c[2]) < 0;
        if (outside) continue;
        ++kept;
        int drawn = 0;
        for (unsigned k = 0; k < clipped_count && !drawn; ++k) drawn = t >= clipped[k].first && t < clipped[k].first + clipped[k].count;
        missing += !drawn;
    }
    CHECK(kept > 0 && !missing && total < mesh->index_count);
    if (failures > prior) {
        fprintf(stderr, "terrain redraw ranges: %u ranges, %u of %u indices, %u triangles reach the fan, %u missing\n",
                clipped_count, total, mesh->index_count, kept, missing);
        return;
    }
    jpt_terrain_draw_t surface = route_draw, overlay = *d, alone = *d;
    overlay.first = alone.first = 0;
    overlay.count = alone.count = mesh->index_count;
    CHECK(read_frame(target, mesh, &surface, &overlay, composite) == 1);
    CHECK(read_frame(target, mesh, &alone, NULL, lone) == 1);
    if (failures > prior) return;
    unsigned inside = 0, outside = 0, error = 0, outside_error = 0, lone_inside = 0, painted = 0;
    unsigned far_outside = 0, empty = 0, uncovered = 0;
    const uint8_t* background = NULL;
    for (unsigned y = 0; y < 240; ++y)
        for (unsigned x = 0; x < 320; ++x) {
            const double distance = fan_inside(x + 1536.0, y + 240.0);
            const unsigned at = 4 * (320 * y + x);
            unsigned e = 0, lone_e = 0;
            for (unsigned c = 0; c < 3; ++c) {
                e += (unsigned)abs(composite[at + c] - pixels[at + c]);
                lone_e += (unsigned)abs(lone[at + c] - pixels[at + c]);
            }
            if (distance > 2) {
                ++inside;
                error += e;
            } else if (distance < -2) {
                ++outside;
                outside_error += e;
            }
            if (distance > 6) {
                ++lone_inside;
                painted += lone_e <= 48;
            } else if (distance < -8) {
                if (!background) background = lone + at;
                ++far_outside;
                empty += !memcmp(lone + at, background, 3);
                uncovered += memcmp(pixels + at, background, 3) != 0;
            }
        }
    if (!(inside > 100 && error <= 3 * inside && outside_error <= 3 * outside && lone_inside > 100 &&
          painted * 20 >= lone_inside * 19 && empty == far_outside && (!needs_outside || uncovered * 2 > far_outside)))
        fprintf(stderr, "terrain redraw composite: inside %u error %u, outside %u error %u, alone %u of %u ground, "
                "background %u of %u (%u ground)\n", inside, error, outside, outside_error, painted, lone_inside,
                empty, far_outside, uncovered);
    CHECK(inside > 100 && error <= 3 * inside && outside_error <= 3 * outside);
    CHECK(lone_inside > 100 && painted * 20 >= lone_inside * 19 && empty == far_outside);
    CHECK(!needs_outside || (far_outside > 100 && uncovered * 2 > far_outside));
}

static jpt_terrain_draw_t checked[sizeof clipped / sizeof *clipped];
static unsigned checked_count;

static int same_redraw(const jpt_terrain_draw_t* a, const jpt_terrain_draw_t* b) {
    return a->first == b->first && a->count == b->count && a->clip_count == b->clip_count &&
           a->depth_scale == b->depth_scale && a->fog_slot == b->fog_slot && a->materials == b->materials &&
           !memcmp(a->clip, b->clip, sizeof a->clip) && !memcmp(a->transform, b->transform, sizeof a->transform) &&
           !memcmp(a->projection, b->projection, sizeof a->projection) && a->offset[0] == b->offset[0] &&
           a->offset[1] == b->offset[1];
}

/* After a redraw the game's draw is skipped: one redraw from the mesh, read back unless the same redraw of the same
 * frame already was, or the fan fallback that draw_fan checked. */
static void finish_redraw(int needs_outside) {
    CHECK(refuse_mesh || no_clip_distance || clipped_count > 0);
    if (clipped_count) {
        int same = clipped_count == checked_count;
        for (unsigned k = 0; k < clipped_count && same; ++k) same = same_redraw(clipped + k, checked + k);
        if (!same) {
            check_clipped_redraw(needs_outside);
            memcpy(checked, clipped, clipped_count * sizeof *clipped);
            checked_count = clipped_count;
        }
        ++redraws;
    }
    clipped_count = 0;
}

/* The coarse polygon over the hill bends away from the mesh under it (IJ 256,5168 lies 0.38 m off its plane). The
 * overlap pass redrawing it must show the mesh's ground there, never the polygon's own. */
static void hill_redraw(uint32_t polygon, const uint32_t grid[9]) {
    const uint32_t ring = MEM32(polygon + 4), buffer = st_alloc(3 * sizeof(jpt_render_vertex_t));
    const jpt_wtd_quad_t *b = &st_mesh.quad[grid[2]], *c = &st_mesh.quad[grid[8]], *bend = &st_mesh.quad[grid[5]];
    jpt_render_vertex_t fan[3];
    const double along = (double)(bend->y - b->y) / (c->y - b->y);
    CHECK(MEM32(polygon) == 3 && ring && bend->x == b->x && b->x == c->x && fabs(bend->s - (b->s + along * (c->s - b->s))) > 100);
    if (failures) return;
    const float corners[3][2] = {
        {(float)st_mesh.quad[grid[0]].x, (float)st_mesh.quad[grid[0]].y},
        {(float)st_mesh.quad[grid[2]].x, (float)st_mesh.quad[grid[2]].y},
        {(float)st_mesh.quad[grid[8]].x, (float)st_mesh.quad[grid[8]].y},
    };
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t v = MEM32(ring + 4u * i);
        const float rhw = st_getf(v + 20);
        const jpt_render_vertex_t tl = {st_getf(v + 12) + .5f, st_getf(v + 16) + .25f, rhw * 1.0025f, rhw,
                                        0xFFFFFFFFu, 95u << 24, st_getf(v + 28), st_getf(v + 32)};
        fan[i] = tl;
    }
    memcpy((void*)ADDR(buffer), fan, sizeof fan);
    MEM8(polygon + 0x71) = MEM8(polygon + 0x73) = 1;
    MEM32(polygon + 0x74) = 1;
    const unsigned before = redraws;
    secondary = fan;
    secondary_xy = corners;
    secondary_count = 3;
    clipped_count = 0;
    const uint32_t previous = stable_terrain_set_polygon(polygon);
    CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, 3));
    finish_redraw(1);
    CHECK(!memcmp(fan, (const void*)ADDR(buffer), sizeof fan));
    /* Clipped at the screen's edge, a fan interpolates sz past the depth cap and its ratios differ: the mesh still
     * redraws it, at the game's bias, and the fan's coarse geometry never cuts through the ground. */
    jpt_render_vertex_t edge[3];
    stable_terrain_stats_t edge_before, edge_after;
    memcpy(edge, fan, sizeof edge);
    edge[1].sz = edge[1].rhw * .97f;
    memcpy((void*)ADDR(buffer), edge, sizeof edge);
    secondary = edge;
    clipped_count = 0;
    stable_terrain_stats(&edge_before);
    CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, 3));
    stable_terrain_stats(&edge_after);
    if (!refuse_mesh && !no_clip_distance) {
        CHECK(clipped_count > 0 && edge_after.fans_biased == edge_before.fans_biased + 1 &&
              edge_after.fans_dropped == edge_before.fans_dropped);
        for (unsigned k = 0; k < clipped_count; ++k) CHECK(clipped[k].depth_scale == 1.0025f);
    }
    finish_redraw(1);
    stable_terrain_set_polygon(previous);
    secondary = NULL;
    secondary_xy = NULL;
    CHECK(redraws == before + 2 && !memcmp(edge, (const void*)ADDR(buffer), sizeof edge));
}

static uint32_t route_polygon;

static void route_frame(const st_region_t* root, const uint32_t grid[9], unsigned pose, int refined) {
    static const double projection[] = {1280, 1280, -1280, 720, 1.0 / 1024};
    static const unsigned coarse[] = {0, 2, 8, 8, 6, 3, 8, 3, 0};
    static const unsigned fine[] = {4, 0, 2, 4, 8, 7, 4, 7, 6, 4, 6, 3, 4, 3, 0, 4, 2, 8};
    const uint32_t camera = MEM32(MEM32(GVA(0x0073F444)) + 0x14u);
    const unsigned count = refined ? 6u : 3u;
    const unsigned* order = refined ? fine : coarse;
    uint32_t polygons[6];
    route_camera(st_m, pose);
    for (unsigned i = 0; i < 4; ++i) st_putf(camera + 0x104 + i * 4, (float)projection[i]);
    st_putf(camera + 0x120, (float)projection[4]);
    st_transform(1);
    st_declare(root);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t ids[] = {grid[order[3*i]], grid[order[3*i+1]], grid[order[3*i+2]]};
        const uint32_t triangle = st_triangle(ids, root, 0, projection);
        polygons[i] = st_alloc(0x7C);
        memcpy((void*)ADDR(polygons[i]), (const void*)ADDR(triangle), 0x10);
    }
    route_mesh = route_fans = 0;
    route_surface = NULL;
    route_polygon = polygons[0];
    st_result_t batch = st_batch(polygons, count);
    CHECK(!batch.guest && batch.skipped == count);
    CHECK(route_mesh == 1 && route_fans == (refuse_mesh || no_clip_distance ? count : 0));
    if (refined && !failures) {
        static const float corners[3][2] = {{240,5168}, {256,5152}, {256,5184}};
        const uint32_t polygon = polygons[count - 1], buffer = st_alloc(3 * sizeof(jpt_render_vertex_t));
        jpt_render_vertex_t fan[3];
        st_submitted(polygon, fan);
        for (unsigned i = 0; i < 3; ++i) {
            fan[i].sz *= 1.0025f;
            fan[i].specular = 95u << 24;
        }
        memcpy((void*)ADDR(buffer), fan, sizeof fan);
        MEM8(polygon + 0x71) = MEM8(polygon + 0x73) = 1;
        MEM32(polygon + 0x74) = 1;
        const unsigned before = redraws;
        secondary = fan;
        secondary_xy = corners;
        secondary_count = 3;
        clipped_count = 0;
        CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, 3));
        const uint32_t previous = stable_terrain_set_polygon(polygon);
        MEM32(polygon + 0x74) = 2;
        CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, 3));
        MEM32(polygon + 0x74) = 1;
        CHECK(!clipped_count && stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, 3));
        finish_redraw(1);
        stable_terrain_set_polygon(previous);
        secondary = NULL;
        CHECK(redraws == before + 1 && !memcmp(fan, (const void*)ADDR(buffer), sizeof fan));
    }
    if (!refined && !failures) hill_redraw(polygons[0], grid);
}

typedef struct {
    uint32_t owner, texel;
    double u, v, lod, depth;
} route_sample_t;

static void check_route_bin(const jpt_terrain_materials_t* m, double x, double y) {
    const double width = (double)m->side * m->cell / m->bin_side;
    const unsigned bx = (unsigned)((x - m->min_x) / width), by = (unsigned)((y - m->min_y) / width);
    const uint32_t* range = m->map + by * (m->bin_side + 1) + bx;
    uint32_t k = range[0];
    for (uint32_t i = 0; i < m->triangles; ++i) {
        const float* t = m->affine + 16u * i;
        if (t[6] < 0 || !patch_contains(t, x, y)) continue;
        while (k < range[1] && m->indices[k] < i) ++k;
        CHECK(k < range[1] && m->indices[k] == i);
    }
}

static route_sample_t route_sample(const uint32_t grid[9], unsigned pose) {
    const jpt_terrain_materials_t* m = patch_materials;
    const float* p = route_surface->points + 3 * grid[4];
    const float* q = route_surface->points + 3 * grid[7];
    const float* r = route_surface->points + 3 * grid[8];
    const double x = 241, y = 5170, z = (14.0 * p[2] + q[2] + r[2]) / 16;
    const double depth = x * st_m[1] + y * st_m[4] + st_m[10];
    const double nx = (x * st_m[0] + y * st_m[3] + st_m[9]) / depth;
    const double ny = (z * st_m[8] + st_m[11]) / depth;
    const double sx = 1280 * nx - 255.5, sy = 480.25 - 1280 * ny;
    /* Invert the local projection on this WTD face for the isotropic LOD reference. */
    const double a = 1280 * (st_m[0] - nx * st_m[1]) / depth;
    const double b = 1280 * (st_m[3] - nx * st_m[4]) / depth;
    const double c = -1280 * (st_m[8] * (r[2] - q[2]) / 16 - ny * st_m[1]) / depth;
    const double d = -1280 * (st_m[8] * (q[2] - p[2]) / 16 - ny * st_m[4]) / depth;
    const double det = fabs(a * d - b * c);
    const float base[] = {m->base_uv[0], 0, m->base_uv[1], 0, m->base_uv[2], m->base_uv[3]};
    route_sample_t s = {0};
    s.depth = depth;
    s.owner = UINT32_MAX;
    s.texel = patch_point_colour(m, x, y, &s.owner);
    const float* t = s.owner == UINT32_MAX ? base : m->affine + 16u * s.owner;
    const unsigned side = s.owner == UINT32_MAX ? m->base_side : m->material_side;
    s.u = x * t[0] + y * t[1] + t[2];
    s.v = x * t[3] + y * t[4] + t[5];
    const double gx = hypot(t[0] * d - t[1] * c, t[3] * d - t[4] * c);
    const double gy = hypot(t[1] * a - t[0] * b, t[4] * a - t[3] * b);
    CHECK(det > 0 && side && isfinite(s.u) && isfinite(s.v));
    s.lod = log2(fmax(1.0, side * fmax(gx, gy) / det));
    const uint32_t light = (uint32_t)((y - m->min_y) / m->cell) * m->side + (uint32_t)((x - m->min_x) / m->cell);
    CHECK(m->light[2 * light] == 255 && !m->light[2 * light + 1] && m->light_rows[31] == 1);
    CHECK(sx > 150 && sx < 157 && sy > 160 && sy < 165);
    if (!failures) {
        const unsigned at = (unsigned)(sy + .5) * 320u + (unsigned)(sx + .5);
        printf("IJ %u depth %.4f triangle %u UV %.6f %.6f LOD estimate %.3f RGB %06X\n",
               2019 + pose, depth, s.owner, s.u, s.v, s.lod, patch_rgb(pixels + 4 * at));
    }
    return s;
}

/* The sampled material alpha at one mip level, bilinearly filtered and wrapped as the shader samples it. */
static double material_alpha(const jpt_terrain_materials_t* m, uint32_t slot, double u, double v, unsigned level) {
    const size_t stride = d3dt_mip_chain_texels(m->material_side, m->material_side, m->material_levels);
    size_t offset = 0;
    for (unsigned i = 0; i < level; ++i) {
        const unsigned w = m->material_side >> i ? m->material_side >> i : 1u;
        offset += (size_t)w * w;
    }
    const unsigned w = m->material_side >> level ? m->material_side >> level : 1u;
    const uint32_t* slice = m->materials + (size_t)slot * stride + offset;
    const double fx = (u - floor(u)) * w - 0.5, fy = (v - floor(v)) * w - 0.5;
    const long x0 = (long)floor(fx), y0 = (long)floor(fy);
    const double tx = fx - x0, ty = fy - y0;
#define TF_ALPHA_AT(x, y) ((slice[(size_t)(((y) % (long)w + (long)w) % (long)w) * w + \
                                   (((x) % (long)w + (long)w) % (long)w)] >> 24) / 255.0)
    const double a = (TF_ALPHA_AT(x0, y0) * (1 - tx) + TF_ALPHA_AT(x0 + 1, y0) * tx) * (1 - ty) +
                     (TF_ALPHA_AT(x0, y0 + 1) * (1 - tx) + TF_ALPHA_AT(x0 + 1, y0 + 1) * tx) * ty;
#undef TF_ALPHA_AT
    return a;
}

/* Real IJ ground points whose top layer is opaque at level 0 but translucent in its averaged mips: the fixed shader
 * must keep their coverage at level 0 so the layer below never appears with distance. */
static void check_mip_coverage(const jpt_terrain_materials_t* m) {
    static const float points[][2] = {
        {604, 5064}, {3376, 1936}, {3451, 1952}, {3536, 1968}, {3411, 1973}, {3504, 1968}, {3600, 1968}
    };
    CHECK(m && m->materials && m->affine && m->material_levels > 5);
    if (!m || !m->materials || !m->affine) return;
    for (unsigned p = 0; p < sizeof points / sizeof points[0]; ++p) {
        uint32_t id = UINT32_MAX;
        const uint32_t colour = patch_point_colour(m, points[p][0], points[p][1], &id);
        CHECK(colour && id < m->triangles);
        if (!colour || id >= m->triangles) continue;
        if (!p) CHECK(id == 2993u);
        const float* t = m->affine + 16u * id;
        const double u = t[0] * points[p][0] + t[1] * points[p][1] + t[2];
        const double v = t[3] * points[p][0] + t[4] * points[p][1] + t[5];
        const double cover = material_alpha(m, (uint32_t)t[6], u, v, 0);
        double lowest = 1.0;
        for (unsigned level = 1; level < m->material_levels; ++level) {
            const double a = material_alpha(m, (uint32_t)t[6], u, v, level);
            if (a < lowest) lowest = a;
        }
        CHECK(cover > 0.99 && lowest < 0.8);
    }
}

static uint32_t words_hash(const void* data, size_t bytes) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < bytes; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

static void check_static_ij(void) {
    uint8_t* bytes = NULL;
    jpt_groff_t* world = tf_world(0, &bytes);
    const uint32_t mark = st_top;
    const int32_t first = st_mesh.nodes[0].child;
    const size_t count = 2048u * 2048u;
    uint8_t* previous = (uint8_t*)malloc(count);
    uint32_t stable[4][2] = {{0}};
    CHECK(world && first >= 0 && previous);
    for (int pass = 0; pass < 2 && !failures; ++pass) {
        stable_terrain_world_loaded("ij.GRF", world);
        const st_region_t root = st_region(0, st_light_texture(1), 0, 0);
        guest_clut_t* ramp = (guest_clut_t*)ADDR(MEM32(MEM32(root.texture + 0x2C) + 8));
        ramp->shade_scale = 30;
        ramp->shade_offset = 1;
        ramp->shaded_rows = 32;
        const int32_t node = first + 2 * pass;
        st_camera_for(&st_mesh.nodes[node]);
        st_transform(1);
        /* The first pass meets the page before the level's lights: the grid must still bake them at the freeze. */
        check_lighting = pass;
        st_light_node(node, root.texture, pass ? 64 : 32, pass ? 21 : 13, 0);
        check_lighting = 1;
        const float quad[4][2] = {{224,5152}, {256,5152}, {256,5184}, {224,5184}};
        light_map = NULL;
        for (int step = 0; step < 2; ++step) {
            route_camera(st_m, pass ? 44 : 43);
            st_transform(1);
            st_declare(&root);
            const uint32_t p = st_polygon_at(quad, 4, 0, &root);
            const st_result_t batch = st_batch(&p, 1);
            CHECK(batch.skipped == (unsigned)step);
        }
        CHECK(light_map && light_map->side == 2048);
        if (!failures && light_map) check_material_grid(light_map);
        if (!failures && !pass && light_map) check_mip_coverage(light_map);
        if (failures) break;
        const size_t chain = d3dt_mip_chain_texels(light_map->material_side, light_map->material_side,
                                                   light_map->material_levels);
        const uint32_t hashes[4] = {
            words_hash(light_map->materials, chain * light_map->material_slices * sizeof *light_map->materials),
            words_hash(light_map->affine, (size_t)light_map->triangles * 64u),
            words_hash(light_map->map, (size_t)light_map->bin_side * (light_map->bin_side + 1u) * sizeof *light_map->map),
            words_hash(light_map->base, d3dt_mip_chain_texels(light_map->base_side, light_map->base_side,
                                                             light_map->base_levels) * sizeof *light_map->base),
        };
        for (unsigned k = 0; k < 4; ++k) {
            if (!pass) stable[k][0] = hashes[k];
            else CHECK(hashes[k] == stable[k][0]);
        }
        unsigned lo = 255, hi = 0, mismatch = 0;
        for (size_t i = 0; i < count; ++i) {
            const uint8_t l = light_map->light[2*i];
            if (!pass) previous[i] = l;
            else if (l != previous[i]) ++mismatch;
            if (l < lo) lo = l;
            if (l > hi) hi = l;
        }
        CHECK(!mismatch && lo >= 8u * 255u / 31u && lo < hi && hi == 26u * 255u / 31u);
    }
    check_lighting = 0;
    light_map = NULL;
    if (world) jpt_groff_close(world);
    free(bytes);
    free(previous);
    st_top = mark;
}

/* The game's CRotate3 Euler matrices for a placement, as v3Rotate applies them. */
static void game_rotation(const jpt_groff_object_t* obj, double m[3][3]) {
    const double rx = obj->rotation[0], ry = obj->rotation[1], rz = obj->rotation[2];
    const double cx = cos(rx), sx = sin(rx), cy = cos(ry), sy = sin(ry), cz = cos(rz), sz = sin(rz);
    const double x[3][3] = { { 1, 0, 0 }, { 0, cx, -sx }, { 0, sx, cx } };
    const double y[3][3] = { { cy, 0, sy }, { 0, 1, 0 }, { -sy, 0, cy } };
    const double z[3][3] = { { cz, -sz, 0 }, { sz, cz, 0 }, { 0, 0, 1 } };
    double t[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) t[i][j] = z[i][0] * y[0][j] + z[i][1] * y[1][j] + z[i][2] * y[2][j];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) m[i][j] = t[i][0] * x[0][j] + t[i][1] * x[1][j] + t[i][2] * x[2][j];
}

static int triangle_contains(const double x[3], const double y[3], double px, double py) {
    int positive = 0, negative = 0;
    for (int i = 0; i < 3; i++) {
        const int j = (i + 1) % 3;
        const double edge = (x[j] - x[i]) * (py - y[i]) - (y[j] - y[i]) * (px - x[i]);
        positive |= edge > 0;
        negative |= edge < 0;
    }
    return !(positive && negative);
}

/* Real Industrial Jungle face 97061: its mud patch is rotated by the game's placement, not the inverse. */
static void check_game_rotation(void) {
    jpt_groff_object_t mixed = {0};
    mixed.rotation[0] = 0.31;
    mixed.rotation[1] = -0.73;
    mixed.rotation[2] = 1.17;
    double expected[3][3], actual[3][3];
    game_rotation(&mixed, expected);
    jpt_groff_rotation(&mixed, actual);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) CHECK(fabs(actual[i][j] - expected[i][j]) < 1e-9);
    uint8_t* bytes = NULL;
    jpt_groff_t* world = tf_world(0, &bytes);
    unsigned index = 0, objects, npoints = 0, ntris = 0, nterrain = 0;
    jpt_groff_object_t obj = {0};
    float* points = NULL;
    uint32_t* triangles = NULL;
    jpt_groff_terrain_triangle_t* terrain = NULL;
    terrain_materials_t* materials = NULL;
    terrain_native_source_t source = {0};
    const char* problem = NULL;
    int covered = 0, source_triangle = 0;
    if (!world) {
        printf("DATA UNAVAILABLE: IJ world rotation\n");
        free(bytes);
        return;
    }
    objects = jpt_groff_object_count(world);
    for (; index < objects; index++) {
        jpt_groff_object(world, index, &obj);
        if (obj.type && !strcmp(obj.type, "CTerrainObj") && obj.name && !strcmp(obj.name, "TrnObj_MuddPatch02-10")) break;
    }
    CHECK(index < objects);
    if (index < objects) {
        game_rotation(&obj, expected);
        jpt_groff_rotation(&obj, actual);
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) CHECK(fabs(actual[i][j] - expected[i][j]) < 1e-9);
        CHECK(jpt_groff_object_mesh(world, index, &points, &npoints, &triangles, &ntris) && npoints && ntris);
        CHECK(jpt_groff_object_terrain(world, index, &terrain, &nterrain) && nterrain == ntris);
        for (unsigned t = 0; t < nterrain && t < ntris; t++) {
            double ex[3], ey[3];
            for (int k = 0; k < 3; k++) {
                const float* p = points + 3u * triangles[3u * t + (unsigned)k];
                const double lx = p[0] * obj.scale, ly = p[1] * obj.scale, lz = p[2] * obj.scale;
                ex[k] = obj.position[0] + expected[0][0] * lx + expected[0][1] * ly + expected[0][2] * lz;
                ey[k] = obj.position[1] + expected[1][0] * lx + expected[1][1] * ly + expected[1][2] * lz;
                CHECK(fabs(terrain[t].x[k] - ex[k]) < 1e-3 && fabs(terrain[t].y[k] - ey[k]) < 1e-3);
            }
            if (triangle_contains(ex, ey, -873.88, 754.06)) covered = 1;
        }
        CHECK(covered);
        jpt_custom_level_set_game(tf_game_file);
        materials = terrain_materials_open("ij.GRF", world, -1024.0f, -512.0f, 2048.0f, 2048.0f);
        if (materials && terrain_materials_native(materials, &source, &problem)) {
            for (unsigned t = 0; t < nterrain && !source_triangle; t++) {
                for (unsigned s = 0; s < source.triangle_count && !source_triangle; s++) {
                    int same = 1;
                    for (int k = 0; k < 3; k++)
                        same &= fabs(source.triangles[s].x[k] - terrain[t].x[k]) < 1e-3 &&
                                fabs(source.triangles[s].y[k] - terrain[t].y[k]) < 1e-3;
                    if (same) source_triangle = 1;
                }
            }
        }
        jpt_custom_level_set_game(NULL);
        CHECK(materials && source_triangle);
        free(source.textures);
        free(source.triangles);
        terrain_materials_close(materials);
    }
    free(points);
    free(triangles);
    free(terrain);
    jpt_groff_close(world);
    free(bytes);
}

/* The same IJ texels stay inside the readback rectangle at all three eye positions. */
static void slope_samples(const jpt_render_vertex_t face[3], const uint8_t* image, int part) {
    double a = 0, b = 0, aa = 0, bb = 0, ab = 0;
    unsigned samples = 0;
    for (int col = 23; col < 59; ++col) {
        if ((part == 1 && col < 32) || (part == 2 && col >= 32)) continue;
        for (int row = 5; row <= col - 7; ++row) {
            const double u = (col + .5) / 64, v = (row + .5) / 64;
            const double w[] = {(1 - u) / face[0].rhw, (u - v) / face[1].rhw, v / face[2].rhw};
            const double depth = w[0] + w[1] + w[2];
            const double sx = (w[0] * face[0].sx + w[1] * face[1].sx + w[2] * face[2].sx) / depth;
            const double sy = (w[0] * face[0].sy + w[1] * face[1].sy + w[2] * face[2].sy) / depth;
            const int x = (int)(sx + .5) - 1536, y = (int)(sy + .5) - 240;
            CHECK(x >= 0 && x < 320 && y >= 0 && y < 240);
            if (failures) return;
            const double ref = (slope_reference[(63 - row) * 64 + col] >> 8) & 255u;
            const double green = image[4 * (y * 320 + x) + 1];
            a += ref;
            b += green;
            aa += ref * ref;
            bb += green * green;
            ab += ref * green;
            ++samples;
        }
    }
    /* Fog changes the mean and contrast. The spatial pattern comes from the independent GRF raster. */
    const double covariance = samples * ab - a * b;
    const double variance = (samples * aa - a * a) * (samples * bb - b * b);
    CHECK(samples == (part == 1 ? 918u : part == 2 ? 144u : 1062u));
    CHECK(variance > 0 && covariance > .75 * sqrt(variance));
}

static const float slope_corners[2][4][2] = {{{604,5064}, {608,5064}, {608,5072}, {604,5068}},
                                             {{600,5064}, {604,5064}, {604,5068}, {0,0}}};

/* One bSplit half as the overlap pass submits it: a depth-biased fan in its own TL buffer. */
static uint32_t slope_fan(uint32_t polygon, const uint32_t vertices[5], int part, jpt_render_vertex_t fan[4]) {
    static const unsigned order[2][4] = {{3, 1, 2, 4}, {0, 3, 4, 0}};
    const unsigned count = part == 1 ? 4u : 3u;
    const uint32_t ring = st_alloc(count * 4u), buffer = st_alloc(count * (uint32_t)sizeof(jpt_render_vertex_t));
    MEM32(polygon) = count;
    MEM32(polygon + 4) = ring;
    MEM8(polygon + 0x71) = MEM8(polygon + 0x73) = 1;
    MEM32(polygon + 0x74) = 1;
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t v = vertices[order[part - 1][i]];
        MEM32(ring + 4u * i) = v;
        const float rhw = st_getf(v + 20);
        const jpt_render_vertex_t tl = {st_getf(v + 12) + .5f, st_getf(v + 16) + .25f, rhw * 1.0025f, rhw,
                                        0xFFFFFFFFu, 95u << 24, st_getf(v + 28), st_getf(v + 32)};
        fan[i] = tl;
    }
    memcpy((void*)ADDR(buffer), fan, count * sizeof *fan);
    return buffer;
}

static void slope_redraw(uint32_t polygon, const uint32_t vertices[5], const jpt_render_vertex_t face[3], int part) {
    const unsigned count = part == 1 ? 4u : 3u;
    const uint32_t texture = MEM32(polygon + 0xC);
    jpt_render_vertex_t fan[4];
    const uint32_t buffer = slope_fan(polygon, vertices, part, fan);
    const uint32_t previous = stable_terrain_set_polygon(polygon);
    const unsigned before = redraws;
    secondary = fan;
    secondary_xy = slope_corners[part - 1];
    secondary_count = count;
    clipped_count = 0;
    /* Over the mesh this frame drew, a terrain polygon of a texture the batch did not bind is redrawn from the mesh
     * too: the game would draw its coarse fan over the ground. Without the mesh it stays the game's. */
    MEM32(polygon + 0xC) = texture + 4;
    CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, count) == !no_clip_distance);
    if (!no_clip_distance) finish_redraw(0);
    MEM32(polygon + 0xC) = texture;
    MEM32(GVA(0x006D0E9C)) = ST_DEVICE + 1;
    CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, count));
    MEM32(GVA(0x006D0E9C)) = ST_DEVICE;
    const uint32_t tv = buffer + (uint32_t)offsetof(jpt_render_vertex_t, tv);
    st_putf(tv, fan[0].tv + 1);
    CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, count));
    st_putf(tv, fan[0].tv);
    CHECK(!clipped_count && stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, count));
    finish_redraw(0);
    if (part == 2) {
        /* A terrain transform that starts no batch leaves the fan on the ground this picture drew. */
        st_transform(1);
        stable_terrain_set_polygon(polygon);
        CHECK(!clipped_count && stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, count));
        finish_redraw(0);
    }
    stable_terrain_set_polygon(previous);
    secondary = NULL;
    CHECK(redraws == before + (part == 2 ? 2u : 1u) + (no_clip_distance ? 0u : 1u) &&
          !memcmp(fan, (const void*)ADDR(buffer), count * sizeof *fan));
    if (!failures && !no_clip_distance) slope_samples(face, composite, part);
}

/* The page the batch bound, drawn where the polygon no longer identifies it, still shows the native ground. */
static void slope_page(uint32_t polygon, const uint32_t vertices[5], const jpt_render_vertex_t face[3], int part,
                       uint32_t page) {
    const unsigned count = part == 1 ? 4u : 3u;
    const uint32_t texture = MEM32(polygon + 0xC);
    jpt_render_vertex_t fan[4];
    const uint32_t buffer = slope_fan(polygon, vertices, part, fan);
    const unsigned before = redraws;
    secondary = fan;
    secondary_xy = slope_corners[part - 1];
    secondary_count = count;
    clipped_count = 0;
    MEM32(GVA(0x006D210C)) = page;
    /* Each way the overlap path lets the page go is counted; a split polygon is the shape gate. Over the mesh, an
     * uncovered texture no longer lets it go: the overlap path redraws the mesh itself. */
    static const unsigned escape_gates[4] = { STABLE_TERRAIN_GATE_FAN_NO_POLYGON, STABLE_TERRAIN_GATE_FAN_UNCOVERED,
                                              STABLE_TERRAIN_GATE_FAN_SHAPE, STABLE_TERRAIN_GATE_FAN_SHAPE };
    for (unsigned escape = 0; escape < 4; ++escape) {
        const uint32_t previous = stable_terrain_set_polygon(escape ? polygon : 0);
        stable_terrain_stats_t gate_before, gate_after;
        if (escape == 1) MEM32(polygon + 0xC) = texture + 4;
        if (escape == 2) MEM32(polygon) = count + 1;
        if (escape == 3) MEM8(polygon + 0x73) = 0;
        const int from_mesh = escape == 1 && !no_clip_distance;
        stable_terrain_stats(&gate_before);
        CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, count));
        stable_terrain_stats(&gate_after);
        const unsigned gated = from_mesh ? 0u : 1u;
        CHECK(gate_after.gates[escape_gates[escape]] == gate_before.gates[escape_gates[escape]] + gated &&
              gate_after.pages_redrawn == gate_before.pages_redrawn + gated &&
              gate_after.polygons_replaced == gate_before.polygons_replaced + (from_mesh ? 1u : 0u));
        finish_redraw(0);
        MEM32(polygon + 0xC) = texture;
        MEM32(polygon) = count;
        MEM8(polygon + 0x73) = 1;
        stable_terrain_set_polygon(previous);
    }
    const uint32_t previous = stable_terrain_set_polygon(0);
    stable_terrain_stats_t stats, failed;
    const unsigned refused = refused_redraws;
    /* A failed submission leaves the page out: the host's ground is already there, and the game's page would show its
     * own adaptive texture over it. */
    stable_terrain_stats(&stats);
    refuse_redraw = 1;
    CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, count));
    refuse_redraw = 0;
    stable_terrain_stats(&failed);
    /* The mesh redraw is refused first, then the fan fallback; without the mesh only the fan is offered. */
    CHECK(refused_redraws == refused + (no_clip_distance ? 1u : 2u) && failed.pages_left_out == stats.pages_left_out + 1 &&
          failed.pages_fallback == stats.pages_fallback && failed.pages_redrawn == stats.pages_redrawn && !clipped_count);
    MEM32(GVA(0x006D210C)) = page + 4;
    CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, count) && !clipped_count);
    MEM32(GVA(0x006D210C)) = 0;
    stable_terrain_set_polygon(previous);
    secondary = NULL;
    CHECK(redraws == before + 4 && !memcmp(fan, (const void*)ADDR(buffer), count * sizeof *fan));
    if (!failures && !no_clip_distance) slope_samples(face, composite, part);
}

static void slope_transition(const st_region_t* root) {
    /* Estimated metres, heading and elevation for frames 602-604. Translate the crop, keeping the focal length. */
    static const double eyes[][5] = {
        {-879.69712, 753.86717, 35.17642, 103.36769, 3.07068},
        {-879.27647, 753.79528, 35.12984, 105.31051, 2.58395},
        {-879.02021, 753.74778, 35.06883, 107.35212, 2.58618}
    };
    static const double projection[] = {625.5, 1952, -625.5, 330, 1.0 / 1024};
    const uint32_t camera = MEM32(MEM32(GVA(0x0073F444)) + 0x14u), bound = st_alloc(0x10);
    const float scale = 254.0f / (256 * 32);
    const st_region_t page = {jpt_wtd_mesh_node(&st_mesh, 576, 5056, 32), root->texture,
                              {scale, 1.0f / 256 - 576 * scale, -scale, 1.0f / 256 + 5088 * scale}};
    CHECK(page.node >= 0 && st_mesh.index_count >= 3 * 97062);
    if (failures) return;
    const uint32_t* ids = st_mesh.indices + 3 * 97061;
    static const int corners[3][3] = {{600,5064,11791}, {608,5064,12359}, {608,5072,12926}};
    for (unsigned i = 0; i < 3; ++i) {
        const jpt_wtd_quad_t* q = &st_mesh.quad[ids[i]];
        CHECK(q->x == corners[i][0] && q->y == corners[i][1] && q->s == corners[i][2]);
    }
    for (unsigned i = 0; i < 4; ++i) st_putf(camera + 0x104 + i * 4, (float)projection[i]);
    st_putf(camera + 0x120, (float)projection[4]);
    for (unsigned k = 0; k < 3 && !failures; ++k) {
        const double* e = eyes[k];
        const double rad = acos(-1.0) / 180, dx = -1024 - e[0], dy = -512 - e[1];
        const double c = cos(e[3] * rad), s = sin(e[3] * rad), ce = cos(e[4] * rad), se = sin(e[4] * rad);
        const double z = -.0028285521548241377 / 8, forward = s * dx + c * dy;
        const double m[] = {c / 4, s * ce / 4, -s * se / 4, -s / 4, c * ce / 4, -c * se / 4,
                            0, z * se, z * ce, c * dx - s * dy, forward * ce - e[2] * se, -forward * se - e[2] * ce};
        for (unsigned i = 0; i < 12; ++i) st_m[i] = (float)m[i];
        st_transform(1);
        st_declare(&page);
        const uint32_t triangle = st_triangle(ids, &page, 0, projection);
        const uint32_t polygon = st_alloc(0x7C), ring = MEM32(triangle + 4);
        memcpy((void*)ADDR(polygon), (const void*)ADDR(triangle), 0x10);
        uint32_t vertices[5];
        for (unsigned i = 0; i < 3; ++i) vertices[i] = MEM32(ring + 4 * i);
        route_mesh = route_fans = 0;
        MEM32(GVA(0x006D210C)) = bound;
        const st_result_t batch = st_batch(&polygon, 1);
        MEM32(GVA(0x006D210C)) = 0;
        CHECK(batch.skipped == 1 && !batch.guest && route_mesh == 1);
        if (failures) return;
        jpt_render_vertex_t face[3];
        memcpy(face, (const void*)ADDR(GVA(0x00738340)), sizeof face);
        if (!no_clip_distance) slope_samples(face, pixels, 0);
        if (!k || failures) continue;
        /* Retail bSplit at the half-edges replaces the first ring and creates the second polygon. */
        for (unsigned i = 0; i < 2; ++i) {
            const uint32_t v = vertices[3 + i] = st_alloc(0x24);
            for (unsigned j = 0; j < 36; j += 4)
                st_putf(v + j, .5f * (st_getf(vertices[0] + j) + st_getf(vertices[1 + i] + j)));
            const double depth = st_getf(v + 4);
            st_putf(v + 12, (float)(projection[1] + projection[0] * st_getf(v) / depth));
            st_putf(v + 16, (float)(projection[3] + projection[2] * st_getf(v + 8) / depth));
            st_putf(v + 20, (float)(projection[4] / depth));
        }
        const uint32_t other = st_alloc(0x7C);
        MEM32(other + 0xC) = root->texture;
        slope_redraw(polygon, vertices, face, 1);
        slope_page(polygon, vertices, face, 1, bound);
        slope_page(other, vertices, face, 2, bound);
        slope_redraw(other, vertices, face, 2);
    }
}

#define RESTORE_SURFACE 0x5C3E0000u
#define RESTORE_DEPTH_MARGIN .01

typedef struct {
    uint32_t polygon;
    double plane[4]; /* normal . camera + plane[3] = 0 */
    double screen[4][2];
} soft_polygon_t;

static float ground_depth[320 * 240];

static int restore_target(uint32_t device, uint32_t surface) {
    return device == ST_DEVICE && surface == RESTORE_SURFACE;
}

/* A polygon the game rasterises itself: a screen rectangle in legacy pixels on a camera plane. */
static soft_polygon_t soft_polygon(const jpt_terrain_draw_t* d, double cx, double cy, double hw, double hh,
                                   const double normal[3], double w) {
    const double corner[4][2] = {{cx - hw, cy - hh}, {cx + hw, cy - hh}, {cx + hw, cy + hh}, {cx - hw, cy + hh}};
    const uint32_t ring = st_alloc(16);
    soft_polygon_t s;
    s.polygon = st_alloc(0x7C);
    MEM32(s.polygon) = 4;
    MEM32(s.polygon + 4) = ring;
    MEM8(s.polygon + 0x71) = 1;
    for (unsigned k = 0; k < 3; ++k) s.plane[k] = normal[k];
    s.plane[3] = w;
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t v = st_alloc(0x24);
        double ray[3];
        pixel_camera(d, corner[i][0], corner[i][1], ray);
        const double depth = -w / (normal[0] * ray[0] + normal[1] * ray[1] + normal[2] * ray[2]);
        st_putf(v, (float)(ray[0] * depth));
        st_putf(v + 4, (float)depth);
        st_putf(v + 8, (float)(ray[2] * depth));
        st_putf(v + 12, (float)(corner[i][0] - d->offset[0]));
        st_putf(v + 16, (float)(corner[i][1] - d->offset[1]));
        st_putf(v + 20, (float)(d->projection[4] / depth));
        MEM32(ring + 4u * i) = v;
        s.screen[i][0] = corner[i][0];
        s.screen[i][1] = corner[i][1];
    }
    return s;
}

static double soft_inside(const soft_polygon_t* s, double sx, double sy) {
    double area = 0, nearest = INFINITY;
    for (unsigned i = 0; i < 4; ++i) {
        const double *a = s->screen[i], *b = s->screen[(i + 1) % 4];
        area += a[0] * b[1] - b[0] * a[1];
    }
    for (unsigned i = 0; i < 4; ++i) {
        const double *a = s->screen[i], *b = s->screen[(i + 1) % 4];
        const double dx = b[0] - a[0], dy = b[1] - a[1];
        const double distance = (area > 0 ? 1 : -1) * (dx * (sy - a[1]) - dy * (sx - a[0])) / hypot(dx, dy);
        if (distance < nearest) nearest = distance;
    }
    return nearest;
}

/* The nearest depth of the frame's mesh through each readback pixel centre, rasterised on the processor. */
static void reference_depth(const jpt_terrain_draw_t* d) {
    const jpt_terrain_mesh_t* mesh = route_surface;
    for (unsigned i = 0; i < 320u * 240u; ++i) ground_depth[i] = INFINITY;
    for (uint32_t t = 0; t + 2 < mesh->index_count; t += 3) {
        double x[3], y[3], inv[3];
        unsigned v = 0;
        for (; v < 3; ++v) {
            double c[3];
            mesh_camera(d, mesh->points + 3u * mesh->indices[t + v], c);
            if (!(c[1] > d->near_y)) break;
            inv[v] = 1.0 / c[1];
            x[v] = c[0] * inv[v] * d->projection[0] + d->projection[1] + d->offset[0] - 1536.0;
            y[v] = c[2] * inv[v] * d->projection[2] + d->projection[3] + d->offset[1] - 240.0;
        }
        if (v < 3) continue;
        const double area = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
        const double lo_x = fmin(x[0], fmin(x[1], x[2])), hi_x = fmax(x[0], fmax(x[1], x[2]));
        const double lo_y = fmin(y[0], fmin(y[1], y[2])), hi_y = fmax(y[0], fmax(y[1], y[2]));
        if (!(fabs(area) > 1e-9) || hi_x < 0 || lo_x > 320 || hi_y < 0 || lo_y > 240) continue;
        const int x0 = (int)fmax(0, floor(lo_x)), x1 = (int)fmin(319, ceil(hi_x));
        const int y0 = (int)fmax(0, floor(lo_y)), y1 = (int)fmin(239, ceil(hi_y));
        for (int py = y0; py <= y1; ++py)
            for (int px = x0; px <= x1; ++px) {
                const double sx = px + .5, sy = py + .5;
                const double w0 = ((x[1] - sx) * (y[2] - sy) - (y[1] - sy) * (x[2] - sx)) / area;
                const double w1 = ((x[2] - sx) * (y[0] - sy) - (y[2] - sy) * (x[0] - sx)) / area;
                const double w2 = 1 - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                const double depth = 1.0 / (w0 * inv[0] + w1 * inv[1] + w2 * inv[2]);
                float* z = ground_depth + py * 320 + px;
                if (depth > d->far_y) continue;
                if (depth < *z) *z = (float)depth;
            }
    }
}

/* 1: the mesh's ground is in front of the polygon through the pixel, 2: the polygon is, 0: too close to tell. */
static int restore_class(const soft_polygon_t* s, const jpt_terrain_draw_t* d, int px, int py) {
    double ray[3];
    const double ground = ground_depth[py * 320 + px];
    pixel_camera(d, px + .5 + 1536.0, py + .5 + 240.0, ray);
    const double depth = -s->plane[3] / (s->plane[0] * ray[0] + s->plane[1] * ray[1] + s->plane[2] * ray[2]);
    if (ground < depth * (1 - RESTORE_DEPTH_MARGIN)) return 1;
    if (!(ground <= depth * (1 + RESTORE_DEPTH_MARGIN))) return 2;
    return 0;
}

static double clip_value4(const float plane[4], const double camera[3]) {
    return plane[0] * camera[0] + plane[1] * camera[2] + plane[2] * camera[1] + plane[3];
}

/* Ranges of the frame's own mesh with the frame's own states, the prerasterised depth bias, the polygon's four screen
 * edges and its plane; no triangle that reaches inside them is left out. */
static void check_restored_draws(void) {
    const jpt_terrain_draw_t* d = &route_draw;
    const jpt_terrain_mesh_t* mesh = route_surface;
    const int prior = failures;
    for (unsigned k = 0; k < restored_count; ++k) {
        const jpt_terrain_draw_t* r = restored + k;
        CHECK(r->keep_depth == 1 && !r->fan && !r->page && r->depth_scale == 1.0025f && r->clip_count == 5);
        CHECK(r->materials == d->materials && r->serial == d->serial && r->fog_slot == d->fog_slot &&
              r->depth_cap == d->depth_cap && r->near_y == d->near_y && r->far_y == d->far_y);
        CHECK(!memcmp(r->transform, d->transform, sizeof r->transform) && !memcmp(r->projection, d->projection, sizeof r->projection) &&
              r->offset[0] == d->offset[0] && r->offset[1] == d->offset[1] && !memcmp(r->uv, d->uv, sizeof r->uv));
        CHECK(!memcmp(r->clip, restored[0].clip, sizeof r->clip));
        CHECK(r->count && r->count % 3u == 0 && r->first % 3u == 0 && (uint64_t)r->first + r->count <= mesh->index_count);
        if (k) CHECK(r->first >= restored[k - 1].first + restored[k - 1].count);
    }
    if (failures > prior || !restored_count) return;
    unsigned missing = 0;
    for (uint32_t t = 0; t + 2 < mesh->index_count; t += 3) {
        double c[3][3];
        for (unsigned v = 0; v < 3; ++v) mesh_camera(d, mesh->points + 3u * mesh->indices[t + v], c[v]);
        int outside = (c[0][1] < d->near_y && c[1][1] < d->near_y && c[2][1] < d->near_y) ||
                      (c[0][1] > d->far_y && c[1][1] > d->far_y && c[2][1] > d->far_y);
        for (unsigned p = 0; p < restored[0].clip_count && !outside; ++p)
            outside = clip_value4(restored[0].clip[p], c[0]) < 0 && clip_value4(restored[0].clip[p], c[1]) < 0 &&
                      clip_value4(restored[0].clip[p], c[2]) < 0;
        int drawn = outside;
        for (unsigned k = 0; k < restored_count && !drawn; ++k) drawn = t >= restored[k].first && t < restored[k].first + restored[k].count;
        missing += !drawn;
    }
    CHECK(!missing);
}

/* The restored ground drawn alone covers every pixel of the polygon the mesh's ground is in front of, none where the
 * polygon is in front, and nothing outside the polygon. Pixels within a pixel of a change of answer are not judged. */
static void check_restored_pixels(const soft_polygon_t* s, unsigned* front, unsigned* behind) {
    static uint8_t kind[320 * 240];
    const jpt_terrain_draw_t* d = &route_draw;
    jpt_terrain_draw_t alone = restored[0];
    const uint8_t* background = NULL;
    unsigned unpainted = 0, painted_behind = 0, outside = 0, painted_outside = 0;
    *front = *behind = 0;
    alone.first = 0;
    alone.count = route_surface->index_count;
    if (restored_count) CHECK(read_frame(target, route_surface, &alone, NULL, lone) == 1);
    if (failures) return;
    for (int py = 0; py < 240; ++py)
        for (int px = 0; px < 320; ++px) {
            kind[py * 320 + px] = (uint8_t)restore_class(s, d, px, py);
            if (!background && soft_inside(s, px + .5 + 1536.0, py + .5 + 240.0) < -8) background = lone + 4 * (py * 320 + px);
        }
    CHECK(background != NULL);
    if (!background) return;
    for (int py = 1; py < 239; ++py)
        for (int px = 1; px < 319; ++px) {
            const double inside = soft_inside(s, px + .5 + 1536.0, py + .5 + 240.0);
            const unsigned at = 4u * (320u * (unsigned)py + (unsigned)px);
            const int painted = restored_count && memcmp(lone + at, background, 3) != 0;
            if (inside < -2) {
                ++outside;
                painted_outside += painted;
                continue;
            }
            const int k = kind[py * 320 + px];
            int same = inside > 2 && k != 0;
            for (int dy = -1; dy <= 1 && same; ++dy)
                for (int dx = -1; dx <= 1 && same; ++dx) same = kind[(py + dy) * 320 + px + dx] == k;
            if (!same) continue;
            if (k == 1) {
                /* Ground the colour of the cleared target cannot show whether it was drawn. */
                if (restored_count && !memcmp(pixels + at, background, 3)) continue;
                ++*front;
                unpainted += !painted;
            } else {
                ++*behind;
                painted_behind += painted;
            }
        }
    if (unpainted || painted_behind || painted_outside)
        fprintf(stderr, "restored ground: %u of %u pixels behind the ground left uncovered, %u of %u in front of it covered, "
                "%u of %u outside it covered\n", unpainted, *front, painted_behind, *behind, painted_outside, outside);
    CHECK(!unpainted && !painted_behind && !painted_outside && outside > 1000);
}

/* Drawn over the frame's ground with its depth, the restored ranges change nothing: same material, light, fog and
 * occlusion. */
static void check_restored_composite(const soft_polygon_t* s) {
    jpt_terrain_draw_t surface = route_draw, overlay = restored[0];
    unsigned inside = 0, outside = 0, error = 0, outside_error = 0;
    overlay.first = 0;
    overlay.count = route_surface->index_count;
    CHECK(read_frame(target, route_surface, &surface, &overlay, composite) == 1);
    if (failures) return;
    for (unsigned y = 0; y < 240; ++y)
        for (unsigned x = 0; x < 320; ++x) {
            const double distance = soft_inside(s, x + .5 + 1536.0, y + .5 + 240.0);
            const unsigned at = 4 * (320 * y + x);
            unsigned e = 0;
            for (unsigned c = 0; c < 3; ++c) e += (unsigned)abs(composite[at + c] - pixels[at + c]);
            if (distance > 2) {
                ++inside;
                error += e;
            } else if (distance < -2) {
                ++outside;
                outside_error += e;
            }
        }
    if (!(error <= 3 * inside && outside_error <= 3 * outside))
        fprintf(stderr, "restored ground over its own: inside %u error %u, outside %u error %u\n", inside, error, outside,
                outside_error);
    CHECK(inside > 1000 && error <= 3 * inside && outside_error <= 3 * outside);
}

static int polygons_depth_tested(void) { return 1; }

/* The game redraws a prerasterised fan only over software polygons (RemovePrerasterized). The ground in front of each
 * software polygon is drawn again from the persistent mesh instead, so what covers the polygon follows the frame's
 * surface, not the game's adaptive triangulation, and the game's fans are left out while that holds. */
static void restore_transition(const st_region_t* root, const uint32_t grid[9]) {
    static jpt_terrain_draw_t coarse[sizeof restored / sizeof *restored];
    const jpt_terrain_draw_t* d = &route_draw;
    const double hw = 40, hh = 30, toward[3] = {0, -1, 0}, tilted[3] = {.5, -.8660254037844386, 0};
    stable_terrain_stats_t before, after;
    double cx = 0, cy = 0, nearest = INFINITY, farthest = 0, ray[3];
    unsigned coarse_count, front = 0, behind = 0;
    int same;
    reference_depth(d);
    for (int y = 60; y <= 180 && !cx; y += 10)
        for (int x = 60; x <= 260 && !cx; x += 10) {
            int covered = 1;
            for (int v = y - 34; v <= y + 34 && covered; ++v)
                for (int u = x - 44; u <= x + 44 && covered; ++u) covered = isfinite(ground_depth[v * 320 + u]);
            if (covered) cx = x + 1536.0, cy = y + 240.0;
        }
    CHECK(cx > 0);
    if (failures) return;
    for (int v = (int)(cy - 240 - hh); v <= (int)(cy - 240 + hh); ++v)
        for (int u = (int)(cx - 1536 - hw); u <= (int)(cx - 1536 + hw); ++u) {
            nearest = fmin(nearest, ground_depth[v * 320 + u]);
            farthest = fmax(farthest, ground_depth[v * 320 + u]);
        }
    pixel_camera(d, cx + .5, cy + .5, ray);
    const double centre = ground_depth[(int)(cy - 240) * 320 + (int)(cx - 1536)];
    const double through = -(tilted[0] * ray[0] + tilted[1] * ray[1] + tilted[2] * ray[2]) * centre;
    CHECK(nearest > 2 * d->near_y && farthest < d->far_y && through > 0);
    if (failures) return;
    const soft_polygon_t across = soft_polygon(d, cx, cy, hw, hh, tilted, through);
    const soft_polygon_t buried = soft_polygon(d, cx, cy, hw, hh, toward, 1.5 * farthest);
    const soft_polygon_t floating = soft_polygon(d, cx, cy, hw, hh, toward, .5 * nearest);
    stable_terrain_set_scene_target(restore_target);
    stable_terrain_stats(&before);
    restored_count = 0;
    stable_terrain_polygon_drawn(across.polygon, RESTORE_SURFACE + 4);
    MEM8(across.polygon + 0x73) = 1;
    stable_terrain_polygon_drawn(across.polygon, RESTORE_SURFACE);
    MEM8(across.polygon + 0x73) = 0;
    stable_terrain_stats(&after);
    CHECK(!restored_count && after.polygons_restored == before.polygons_restored && after.restore_failures == before.restore_failures);

    /* Across the slope: part of it in front of the ground, part behind. */
    stable_terrain_polygon_drawn(across.polygon, RESTORE_SURFACE);
    stable_terrain_stats(&after);
    CHECK(restored_count >= 1 && after.polygons_restored == before.polygons_restored + 1 &&
          after.restore_draws == before.restore_draws + restored_count && after.restore_failures == before.restore_failures);
    if (!failures) check_restored_draws();
    if (!failures) check_restored_pixels(&across, &front, &behind);
    CHECK(front > 100 && behind > 100);
    if (!failures) check_restored_composite(&across);
    memcpy(coarse, restored, restored_count * sizeof *restored);
    coarse_count = restored_count;

    restored_count = 0;
    stable_terrain_polygon_drawn(buried.polygon, RESTORE_SURFACE);
    CHECK(restored_count >= 1);
    if (!failures) check_restored_draws();
    if (!failures) check_restored_pixels(&buried, &front, &behind);
    CHECK(front > 1000 && !behind);
    restored_count = 0;
    stable_terrain_polygon_drawn(floating.polygon, RESTORE_SURFACE);
    if (!failures) check_restored_draws();
    if (!failures) check_restored_pixels(&floating, &front, &behind);
    CHECK(!front && behind > 1000);
    if (failures) goto done;

    {
        const uint32_t polygon = route_polygon, ring = MEM32(polygon + 4), buffer = st_alloc(3 * sizeof(jpt_render_vertex_t));
        jpt_render_vertex_t fan[3];
        CHECK(MEM32(polygon) == 3 && ring);
        if (failures) goto done;
        for (unsigned i = 0; i < 3; ++i) {
            const uint32_t v = MEM32(ring + 4u * i);
            const float rhw = st_getf(v + 20);
            const jpt_render_vertex_t tl = {st_getf(v + 12) + .5f, st_getf(v + 16) + .25f, rhw * 1.0025f, rhw,
                                            0xFFFFFFFFu, 95u << 24, st_getf(v + 28), st_getf(v + 32)};
            fan[i] = tl;
        }
        memcpy((void*)ADDR(buffer), fan, sizeof fan);
        MEM8(polygon + 0x71) = MEM8(polygon + 0x73) = 1;
        MEM32(polygon + 0x74) = 1;
        const uint32_t previous = stable_terrain_set_polygon(polygon);
        stable_terrain_stats(&before);
        clipped_count = restored_count = 0;
        CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, 3));
        stable_terrain_stats(&after);
        CHECK(after.fans_left_out == before.fans_left_out + 1 && !clipped_count && !restored_count);
        /* A ground that cannot be drawn again leaves the rest of the frame to the game's fans, and to the game's own
         * draw when they fail too: never a hole. */
        refuse_restore = 1;
        stable_terrain_polygon_drawn(across.polygon, RESTORE_SURFACE);
        refuse_restore = 0;
        stable_terrain_polygon_drawn(across.polygon, RESTORE_SURFACE);
        stable_terrain_stats(&before);
        CHECK(before.restore_failures == after.restore_failures + 1 && before.polygons_restored == after.polygons_restored &&
              !restored_count);
        /* Polygons tested against the scene's depth need no ground over them, even in a frame that refused it. */
        stable_terrain_set_depth_tested(polygons_depth_tested);
        stable_terrain_polygon_drawn(across.polygon, RESTORE_SURFACE);
        CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, 3));
        stable_terrain_set_depth_tested(NULL);
        stable_terrain_stats(&after);
        CHECK(after.fans_left_out == before.fans_left_out + 1 && after.polygons_restored == before.polygons_restored &&
              after.restore_failures == before.restore_failures && !restored_count);
        before = after;
        const unsigned refused = refused_redraws;
        secondary = fan;
        secondary_count = 3;
        refuse_redraw = 1;
        CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, buffer, 3));
        refuse_redraw = 0;
        secondary = NULL;
        stable_terrain_set_polygon(previous);
        stable_terrain_stats(&after);
        CHECK(refused_redraws == refused + 2 && after.fans_left_out == before.fans_left_out &&
              !memcmp(fan, (const void*)ADDR(buffer), sizeof fan));
        if (failures) goto done;
    }

    /* Another triangulation of the same ground: the same ranges, planes and states. */
    stable_terrain_set_scene_target(NULL);
    route_frame(root, grid, 44, 1);
    stable_terrain_set_scene_target(restore_target);
    restored_count = 0;
    stable_terrain_polygon_drawn(across.polygon, RESTORE_SURFACE);
    same = !failures && restored_count == coarse_count;
    for (unsigned k = 0; k < restored_count && same; ++k)
        same = same_redraw(restored + k, coarse + k) && restored[k].keep_depth == coarse[k].keep_depth;
    CHECK(same);

    /* A polygon drawn through Direct3D or without a Lock gets no ground drawn in front of it here, so from then on the
     * frame's fans cover it again instead of being left out. */
    for (int path = 0; path < 2 && !failures; ++path) {
        stable_terrain_set_scene_target(NULL);
        route_frame(root, grid, 44, 1);
        stable_terrain_set_scene_target(restore_target);
        stable_terrain_stats(&before);
        restored_count = 0;
        MEM32(across.polygon + 0x74) = path ? 0u : 1u;
        stable_terrain_polygon_drawn(across.polygon, path ? 0u : RESTORE_SURFACE);
        MEM32(across.polygon + 0x74) = 0;
        stable_terrain_polygon_drawn(across.polygon, RESTORE_SURFACE);
        stable_terrain_stats(&after);
        CHECK(!restored_count && after.polygons_restored == before.polygons_restored &&
              after.restore_failures == before.restore_failures + 1);
    }
done:
    stable_terrain_set_scene_target(NULL);
    restored_count = 0;
}

static void route_transition(const st_region_t* root) {
    static const int32_t heights[9] = {17783, 16272, 14761, 16316, 14824, 13412, 15034, 13554, 11791};
    static uint8_t baseline[sizeof pixels];
    uint32_t grid[9], mark = st_top;
    route_sample_t previous = {0};
    const unsigned generation = jpt_session_world_generation();
    CHECK(jpt_session_restart_begin("ij.scn", JPT_SOURCE_RETAIL) == JPT_RESTART_SCENE_RELOAD);
    jpt_session_level_begin(JPT_REASON_RESTART, "ij.scn", JPT_SOURCE_RETAIL);
    jpt_session_level_end(1, 0);
    jpt_session_restart_end(1);
    CHECK(jpt_session_world_generation() == generation);
    for (int i = 0; i < 9; ++i) {
        uint32_t j = 0;
        while (j < st_mesh.point_count &&
               (st_mesh.quad[j].x != 224 + i % 3 * 16 || st_mesh.quad[j].y != 5152 + i / 3 * 16)) ++j;
        CHECK(j < st_mesh.point_count && st_mesh.quad[j].s == heights[i]);
        grid[i] = j;
    }
    if (failures) return;
    route_active = 1;
    no_clip_distance = 0;
    clipped_count = checked_count = 0;
    refuse_mesh = 1;
    route_frame(root, grid, 43, 0);
    refuse_mesh = 0;
    for (unsigned pose = 43; pose <= 44 && !failures; ++pose) {
        /* Retail switches the centre on at 2063. Change only topology at each eye position. */
        route_frame(root, grid, pose, pose == 44);
        if (failures || !route_surface) break;
        if (no_clip_distance) {
            fprintf(stderr, "IJ mesh readback unavailable without clip distances, checked fan fallback\n");
            continue;
        }
        CHECK(route_surface->point_count == st_mesh.point_count);
        CHECK(!memcmp(route_surface->indices, st_mesh.indices, st_mesh.index_count * sizeof(uint32_t)));
        if (failures) break;
        const float* p = route_surface->points + 3 * grid[4];
        CHECK(p[0] == 240 && p[1] == 5168 && p[2] == -8.0f * (float)heights[4]);
        const double depth = p[0] * st_m[1] + p[1] * st_m[4] + st_m[10];
        const double jump = fabs(st_m[8] * (p[2] + 4.0 * (heights[0] + heights[8])) * 1280 / depth);
        CHECK(depth > 23 && depth < 25 && jump > 5.5 && jump < 5.7);
        const route_sample_t sample = route_sample(grid, pose);
        if (pose == 43) {
            for (int i = -1; i <= 1; ++i) {
                check_route_bin(patch_materials, 256 + i / 1024.0, 5170);
                check_route_bin(patch_materials, 241, 5152 + i / 1024.0);
            }
            previous = sample;
        } else {
            CHECK(previous.owner == sample.owner && previous.texel == sample.texel);
            CHECK(previous.u == sample.u && previous.v == sample.v && fabs(previous.lod - sample.lod) < .1);
            CHECK(previous.depth - sample.depth > .17 && previous.depth - sample.depth < .18);
            CHECK(memcmp(baseline, pixels, sizeof pixels) != 0);
        }
        memcpy(baseline, pixels, sizeof pixels);
        unsigned detail = 0;
        for (size_t i = 4; i < sizeof pixels; i += 4)
            if (pixels[i+1] != pixels[i-3]) ++detail;
        CHECK(detail > 320);
        route_frame(root, grid, pose, pose != 44);
        CHECK(!memcmp(baseline, pixels, sizeof pixels));
    }
    if (!failures && !no_clip_distance && route_surface) restore_transition(root, grid);
    if (!failures && !no_clip_distance && route_surface) route_clip();
    if (!failures) slope_transition(root);
    route_active = 0;
    st_top = mark;
}

static void load_ground(int beach, jpt_level_reason_t reason) {
    const unsigned previous = loads;
    stable_terrain_stats_t stats;
    uint8_t* bytes = NULL;
    size_t length = 0;
    expected_triangles = beach ? 5187u : 11380u;
    expected_materials = beach ? 79u : 55u;
    draws = 0;
    st_top = ST_HEAP;
    CHECK(st_globals());
    jpt_wtd_mesh_free(&st_mesh);
    CHECK(st_read(beach ? TF_IJ_DATA "be.wtd" : TF_IJ_DATA "ij.wtd", &bytes, &length) && st_mesh_of(bytes, length));
    free(bytes);
    if (failures) return;
    jpt_session_level_begin(reason, beach ? "be.scn" : "ij.scn", JPT_SOURCE_RETAIL);
    jpt_level_world_original(beach ? TF_IJ_DATA "be.GRF" : TF_IJ_DATA "ij.GRF");
    stable_terrain_stats(&stats);
    CHECK(loads == previous + 1 && stats.ready && !stats.refused && stats.points == st_mesh.point_count);
    CHECK(stats.materials_triangles >= expected_triangles && stats.map_side == 2048 && stats.map_density == 1);
    jpt_session_level_end(!failures, 0);
    if (failures) return;
    const st_region_t root = st_region(0, st_light_texture(1), 0, 0);
    st_light_node(0, root.texture, 32, 31, 0);
    ground_frame(&root, 1);
    const uint64_t lit = ground_frame(&root, 0);
    if (failures) return;
    if (!previous) memcpy(beach_pixels, pixels, sizeof pixels);
    else CHECK((memcmp(beach_pixels, pixels, sizeof pixels) == 0) == beach);
    if (beach && reason == JPT_REASON_TRANSITION) {
        const unsigned generation = jpt_session_world_generation();
        CHECK(jpt_session_restart_begin("be.scn", JPT_SOURCE_RETAIL) == JPT_RESTART_SCENE_RELOAD);
        jpt_session_level_begin(JPT_REASON_RESTART, "be.scn", JPT_SOURCE_RETAIL);
        jpt_session_level_end(1, 0);
        jpt_session_restart_end(1);
        CHECK(generation == jpt_session_world_generation() && ground_frame(&root, 0) == lit);
    }
    if (loads <= 2) compare_patch(&root);
    if (failures) return;
    st_light_node(0, root.texture, 64, 17, 0);
    CHECK(ground_frame(&root, 0) == lit);
    if (!beach && !failures) {
        const unsigned side = patch_materials->side;
        const unsigned centre = 2u * ((side / 2) * side + side / 2);
        const uint32_t revision = patch_materials->revision;
        st_light_node(0, root.texture, 64, 17, 1);
        CHECK(patch_materials->revision == revision && !patch_materials->light[centre + 1]);
        st_light_node(0, root.texture, 64, 8, 1);
        CHECK(patch_materials->light[centre] == 255 && patch_materials->light[centre + 1] == (17 - 8) * 255 / 31);
        CHECK(!patch_materials->light[1] && ground_frame(&root, 0) < lit);
        st_light_node(0, root.texture, 64, 17, 1);
        CHECK(!patch_materials->light[centre + 1] && ground_frame(&root, 0) == lit);
    }
    st_light_node(0, root.texture, 32, 31, 0);
    st_light_node(0, root.texture, 32, 8, 1);
    const uint64_t partial = ground_frame(&root, 0);
    CHECK(partial < lit && partial * 2 > lit);
    st_light_node(0, root.texture, 32, 31, 1);
    CHECK(ground_frame(&root, 0) == lit);
    st_light_node(0, root.texture, 32, 8, 2);
    const uint64_t dim = ground_frame(&root, 0);
    CHECK(dim * 100 > lit * 12 && dim * 100 < lit * 40);
    if (!beach && !failures) {
        st_light_node(0, root.texture, 32, 31, 2);
        route_transition(&root);
        if (!failures) check_static_ij();
    }
}

/* Any one file counts as installed, so a partial install still fails. */
static int retail_ground_present(void) {
    return jpt_fs_exists(TF_IJ_DATA "be.GRF") || jpt_fs_exists(TF_IJ_DATA "be.wtd") ||
           jpt_fs_exists(TF_IJ_DATA "ij.GRF") || jpt_fs_exists(TF_IJ_DATA "ij.wtd");
}

int tf_terrain_activation(tf_readback_fn readback, void* context, unsigned red_channel, int point_filter,
                          tf_recreate_fn recreate) {
    char error[256];
    jpt_session_info_t session = {0};
    uint8_t marker = 0, *data = &marker;
    size_t length = 1;
    CHECK(!st_read(TF_IJ_DATA "ij.wtd/invalid", &data, &length) && !data && !length);
    check_keyed_mips();
    check_game_rotation();
    session.kind = JPT_SESSION_CAMPAIGN;
    read_frame = readback;
    target = context;
    red = red_channel;
    point_sampling = point_filter;
    recreate_target = recreate;
    jpt_profile_reset();
    if (!jpt_profile_activate(jpt_game_version_by_id("en-116"), error, sizeof error)) return 0;
    st_arena = (uint8_t*)calloc(1, ST_SIZE);
    if (!st_arena) return 0;
    g_mem_base = (ptrdiff_t)((uintptr_t)st_arena - (uintptr_t)ST_BASE);
    st_setenv("");
    CHECK(stable_terrain_enabled());
    st_setenv("0");
    CHECK(!stable_terrain_enabled());
    st_setenv("1");
    CHECK(stable_terrain_enabled());
    stable_terrain_install(draw_fan, scene_lights);
    CHECK(s_terrain_texture && lift_region_terrain_transform_hook && lift_region_terrain_vertices_hook);
    jpt_session_begin(&session);
    jpt_custom_level_set_game(tf_game_file);
    jpt_level_world_set_loaded(world_loaded);
    const int retail = retail_ground_present();
    if (!retail) printf("DATA UNAVAILABLE: IJ terrain activation\n");
    if (retail && !failures) load_ground(1, JPT_REASON_NEW_GAME);
    if (retail && !failures) load_ground(0, JPT_REASON_TRANSITION);
    if (retail && !failures) load_ground(1, JPT_REASON_TRANSITION);
    CHECK(jpt_session_reason(1, 0) == JPT_REASON_LOAD_SAVE);
    if (retail && !failures) load_ground(1, JPT_REASON_LOAD_SAVE);
    jpt_level_world_set_loaded(NULL);
    jpt_custom_level_set_game(NULL);
    stable_terrain_world_loaded(NULL, NULL);
    jpt_wtd_mesh_free(&st_mesh);
    jpt_session_end();
    jpt_profile_reset();
    free(st_arena);
    st_arena = NULL;
    g_mem_base = 0;
    return !failures && loads == (retail ? 4u : 0u);
}
