#ifndef JPT_IJ_ROUTE_H
#define JPT_IJ_ROUTE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jpt_fs.h"
#include "jpt_geometry_bridge.h"
#include "jpt_groff.h"
#include "jpt_szdd.h"
#include "continuous_3d.h"

typedef const uint8_t* (*ij_draw_fn)(void*, const jpt_geometry_packet_t*);

static const struct { unsigned x, y, size; } leaf_boxes[] = {
    { 4, 4, 128 }, { 140, 4, 88 }, { 240, 4, 64 }, { 4, 144, 48 }, { 64, 144, 32 }
};

static float small_leaf_width(unsigned i) {
    float area = 3.75f + (float)i * 0.25f;
    uint32_t bits;
    memcpy(&bits, &area, sizeof bits);
    return continuous_texture_area(0x10Cu, bits) > 0x40800000u ? area * .5f : 0.0f;
}

/* Guest integer coordinates are sample centres. Avoid both wrap and half-period ties, even at odd periods. */
static float leaf_origin(unsigned edge) { return (float)edge - .25f; }

static void check_leaf_pixels(const uint8_t* pixels, unsigned r) {
    for (unsigned i = 0; i < 3; ++i) {
        const uint8_t* p = pixels + 4u * (320u * 204u + 16u + 8u * i);
        CHECK(p[1] < 32 && p[r] > 192 && p[2 - r] < 32, "visible cutout at area %.2f", 3.75 + .25 * i);
    }
    for (unsigned i = 0; i < sizeof leaf_boxes / sizeof leaf_boxes[0]; ++i) {
        unsigned n = leaf_boxes[i].size, red = 0, green = 0;
        for (unsigned y = leaf_boxes[i].y; y < leaf_boxes[i].y + n; ++y)
            for (unsigned x = leaf_boxes[i].x; x < leaf_boxes[i].x + n; ++x) {
                const uint8_t* p = pixels + 4u * (320u * y + x);
                red += p[1] < 32 && p[r] > 128 && p[2 - r] < 32;
                green += p[1] > 192 && p[0] < 32 && p[2] < 32;
            }
        CHECK(red * 10 >= 4 * n * n && red * 10 <= 6 * n * n && green + red >= n * n * 9 / 10,
              "cutout at %u pixels: %u red and %u uncovered", n, red, green);
    }
}

static void check_leaf_depth(const uint8_t* pixels, unsigned r, int ao) {
    for (unsigned stripe = 0; stripe < 8; ++stripe) {
        const uint8_t* hole = pixels + 4u * (320u * 180u + 148u + 16u * stripe);
        const uint8_t* solid = hole + 4u * 8u;
        CHECK(hole[1] > 192 && hole[0] < 32 && hole[2] < 32 && solid[1] < 32 &&
              solid[r] > 192 && solid[2 - r] < 32,
              "zero-alpha texels admit the later draw, solid texels keep depth (AO %d, stripe %u)", ao, stripe);
    }
}

static unsigned ij_find(const jpt_groff_t* g, const char* name, jpt_groff_object_t* obj) {
    unsigned count = jpt_groff_object_count(g);
    for (unsigned i = 0; i < count; ++i) {
        jpt_groff_object(g, i, obj);
        if (obj->name && !strcmp(obj->name, name)) return i;
    }
    return count;
}

static int ij_packet(jpt_geometry_packet_t* p, const jpt_groff_t* g, unsigned index,
                     const jpt_groff_object_t* placed, const float* pose) {
    float* points = NULL;
    uint32_t* triangles = NULL;
    float camera[12], m[12];
    double rotation[3][3];
    if (!jpt_geometry_presence(pose, camera)) return 0;
    jpt_groff_rotation(placed, rotation);
    for (unsigned i = 0; i < 3; ++i) {
        m[9 + i] = (float)placed->position[i] - camera[9 + i];
        for (unsigned j = 0; j < 3; ++j) m[3 * i + j] = (float)(rotation[j][i] * placed->scale);
    }
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 3; ++j) {
            const float *a = m + 3 * i, *b = camera + 3 * j;
            p->object_to_camera[i * 3 + j] = (a[0]*b[0] + a[1]*b[1] + a[2]*b[2]) / 1000.0f;
        }
    p->near_clip = .0001f;
    p->far_clip = 1;
    p->mesh = p->lod = index + 1;
    int ok = jpt_groff_object_mesh(g, index, &points, &p->point_count, &triangles, &p->triangle_count) &&
             p->point_count && p->point_count <= JPT_GEOMETRY_POINTS &&
             p->triangle_count && p->triangle_count <= JPT_GEOMETRY_TRIANGLES;
    if (ok) {
        memcpy(p->points, points, p->point_count * sizeof p->points[0]);
        for (unsigned i = 0; i < p->triangle_count * 3; ++i) {
            if (triangles[i] >= p->point_count) ok = 0;
            p->triangles[i / 3][i % 3] = (uint16_t)triangles[i];
        }
    }
    free(points);
    free(triangles);
    return ok;
}

static int ij_landmark(const jpt_geometry_packet_t* p, const uint8_t* pixels, unsigned width, unsigned height) {
    const float* m = p->object_to_camera;
    for (unsigned i = 0; i < p->point_count; ++i) {
        const float* v = p->points[i];
        float depth = v[0]*m[1] + v[1]*m[4] + v[2]*m[7] + m[10];
        if (!(depth >= p->near_clip && depth <= p->far_clip)) continue;
        float x = p->origin[0] + p->scale[0] * (v[0]*m[0] + v[1]*m[3] + v[2]*m[6] + m[9]) / depth;
        float y = p->origin[1] + p->scale[1] * (v[0]*m[2] + v[1]*m[5] + v[2]*m[8] + m[11]) / depth;
        if (!(x >= 2 && x < (float)width - 2 && y >= 2 && y < (float)height - 2)) continue;
        for (unsigned row = (unsigned)y - 2; row <= (unsigned)y + 2; ++row)
            for (unsigned col = (unsigned)x - 2; col <= (unsigned)x + 2; ++col) {
                const uint8_t* c = pixels + 4 * (row * width + col);
                if (c[1] < 50 && c[0] > 140 && c[2] > 140) return 1;
            }
    }
    return 0;
}

static void ij_route(unsigned width, unsigned height, unsigned world, ij_draw_fn draw, void* context, int required) {
    static const char* const names[] = {
        "Vcanopy03-72", "V_CubanPalmA-120", "VCubanPalmB-69",
        "TPV_RockMR_A-75", "TPV_RockMR_B-46", "TPVtoniarock00-84", "TRocB_16InchDia-93",
        "TPV_RockMR_A-76", "TPV_RockMR_B-47", "Vstickj00-03", "Vmossylog00-05"
    };
    static const unsigned triangles[][3] = {
        { 199, 59, 44 }, { 139, 10, 6 }, { 135, 10, 6 },
        { 28 }, { 34 }, { 48 }, { 16 }, { 28 }, { 34 }, { 20 }, { 20 }
    };
    static const struct { unsigned frame; float pose[8]; } camera[] = {
        { 1755, { -996.23f, 828.11f, 35.97f, 0.3752f, 0.0000f, 0.0000f, -0.9270f, 1 } },
        { 1927, { -983.49f, 822.24f, 34.68f, 0.3325f, 0.0017f, -0.0047f, -0.9431f, 1 } },
        { 1839, { -994.00f, 828.21f, 34.08f, 0.3752f, 0.0000f, 0.0000f, -0.9270f, 1 } },
        { 1935, { -982.46f, 821.16f, 34.72f, 0.3325f, 0.0017f, -0.0047f, -0.9431f, 1 } },
        { 2019, { -976.95f, 810.05f, 34.81f, 0.3325f, 0.0017f, -0.0047f, -0.9431f, 1 } },
        { 2096, { -969.36f, 798.91f, 35.65f, 0.3328f, 0.0017f, -0.0047f, -0.9430f, 1 } },
        { 2040, { -975.04f, 806.63f, 34.92f, 0.3327f, 0.0017f, -0.0047f, -0.9430f, 1 } },
        { 2116, { -966.80f, 796.06f, 34.60f, 0.3329f, 0.0017f, -0.0047f, -0.9429f, 1 } },
        { 2049, { -974.17f, 805.35f, 35.02f, 0.3327f, 0.0017f, -0.0047f, -0.9430f, 1 } },
        { 2123, { -965.92f, 795.11f, 34.73f, 0.3329f, 0.0017f, -0.0047f, -0.9429f, 1 } },
        { 2056, { -973.40f, 804.25f, 35.13f, 0.3327f, 0.0017f, -0.0047f, -0.9430f, 1 } },
        { 2128, { -965.14f, 794.30f, 34.85f, 0.3400f, 0.0017f, -0.0047f, -0.9404f, 1 } },
        { 2202, { -952.70f, 781.64f, 34.88f, 0.4998f, 0.0000f, 0.0000f, -0.8661f, 1 } },
        { 2262, { -941.19f, 775.91f, 35.02f, 0.5827f, -0.0015f, 0.0020f, -0.8127f, 1 } },
        { 2211, { -951.08f, 780.40f, 34.87f, 0.5170f, -0.0013f, 0.0021f, -0.8560f, 1 } },
        { 2270, { -939.38f, 775.61f, 34.99f, 0.5827f, -0.0015f, 0.0020f, -0.8127f, 1 } },
    };
    uint64_t length = 0;
    static const char* const paths[] = {
        "game/versions/en-116/data/ij.GRF", "game/versions/ru-116/data/ij.GRF",
        "game/versions/es-117/data/ij.GRF", "game/versions/ptbr-117/data/ij.GRF", "game/data/ij.GRF"
    };
    jpt_fs_file_t* file = NULL;
    for (unsigned i = 0; !file && i < sizeof paths / sizeof paths[0]; ++i)
        file = jpt_fs_open_read(paths[i], &length);
    if (!file) {
        puts("DATA UNAVAILABLE: Industrial Jungle GRF");
        CHECK(!required, "IJ route needs local retail data");
        return;
    }
    size_t size = length && length < 64u * 1024u * 1024u ? (size_t)length : 0;
    uint8_t* bytes = size ? malloc(size) : NULL;
    int loaded = bytes && jpt_fs_read_at(file, 0, bytes, size);
    jpt_fs_close(file);
    if (loaded && jpt_szdd_is(bytes, size)) {
        uint8_t* expanded = jpt_szdd_expand(bytes, size, &size);
        free(bytes);
        bytes = expanded;
    }
    char problem[160] = "read failed";
    jpt_groff_t* g = loaded && bytes ? jpt_groff_open("ij.GRF", bytes, size, problem, sizeof problem) : NULL;
    CHECK(g, "IJ route: %s", problem);
    if (!g) { free(bytes); return; }
    jpt_geometry_toggle();
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) {
        jpt_groff_object_t obj;
        unsigned instance = ij_find(g, names[i], &obj);
        CHECK(instance < jpt_groff_object_count(g), "IJ instance %s", names[i]);
        if (instance >= jpt_groff_object_count(g)) continue;
        for (unsigned view = 0; view < (i >= 2 ? 2u : 1u); ++view) {
            unsigned sample = (i < 3 ? 0 : 2u * (i - 3u)) + view;
            for (unsigned lod = 0; lod < (i >= 3 ? 1u : 3u); ++lod) {
                unsigned index = instance;
                if (lod) {
                    jpt_groff_value_t detail;
                    jpt_groff_object_t model;
                    int found = jpt_groff_value_named(g, obj.values, lod == 1 ? "Detail1" : "Detail2", &detail) &&
                                detail.type == JPT_GROFF_VALUE_TEXT && detail.text;
                    CHECK(found, "IJ detail %u of %s", lod, names[i]);
                    if (!found) continue;
                    index = ij_find(g, detail.text, &model);
                }
                jpt_geometry_packet_t p = { 0 };
                int valid = index < jpt_groff_object_count(g) && ij_packet(&p, g, index, &obj, camera[sample].pose);
                CHECK(valid, "IJ mesh %s LOD %u", names[i], lod);
                if (!valid) continue;
                CHECK(p.triangle_count == triangles[i][lod], "IJ %s LOD %u has %u triangles",
                      names[i], lod, p.triangle_count);
                p.world = world;
                p.instance = instance + 1;
                p.frame = camera[sample].frame;
                p.viewport[2] = (float)width;
                p.viewport[3] = (float)height;
                p.origin[0] = (float)width * .5f;
                p.origin[1] = (float)height * .5f;
                /* Crop around small props without changing the world transform or camera pose. */
                unsigned zoom = i >= 3 ? 12u : 1u;
                p.scale[0] = p.origin[0] * (float)zoom;
                p.scale[1] = -p.scale[0];
                if (zoom > 1) {
                    float depth = p.object_to_camera[10];
                    CHECK(depth > p.near_clip && depth < p.far_clip, "IJ depth %s", names[i]);
                    if (!(depth > p.near_clip && depth < p.far_clip)) continue;
                    p.origin[0] -= p.scale[0] * p.object_to_camera[9] / depth;
                    p.origin[1] -= p.scale[1] * p.object_to_camera[11] / depth;
                }
                jpt_geometry_invalidate();
                p.revision = jpt_geometry_revision();
                const uint8_t* pixels = draw(context, &p);
                CHECK(pixels, "IJ readback %s LOD %u", names[i], lod);
                if (!pixels) continue;
                unsigned count = 0, x0 = width, x1 = 0, y0 = height, y1 = 0;
                for (unsigned y = 0; y < height; ++y)
                    for (unsigned x = 0; x < width; ++x) {
                        const uint8_t* c = pixels + 4 * (y * width + x);
                        if (c[1] >= 50 || c[0] <= 140 || c[2] <= 140) continue;
                        ++count;
                        if (x < x0) x0 = x;
                        if (y < y0) y0 = y;
                        if (x > x1) x1 = x;
                        if (y > y1) y1 = y;
                    }
                printf("IJ %u %s zoom=%u lod=%u triangles=%u wire-pixels=%u bounds=%u,%u..%u,%u\n",
                       p.frame, names[i], zoom, lod, p.triangle_count, count, x0, y0, x1, y1);
                CHECK(count && ij_landmark(&p, pixels, width, height), "IJ projected edges %s LOD %u", names[i], lod);
            }
        }
    }
    jpt_geometry_toggle();
    jpt_groff_close(g);
    free(bytes);
}
#endif
