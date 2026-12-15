#ifndef JPT_WTD_H
#define JPT_WTD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Terrain heights decoded from a level's wavelet terrain file (".wtd"), at the full detail the data holds. */
typedef struct jpt_wtd jpt_wtd_t;

typedef struct {
    int quad_x0, quad_y0, quad_size;
    float world_x0, world_y0, world_w, world_h;
    float quad_to_world[4]; /* x scale, x offset, y scale, y offset */
    float world_to_quad[4];
    float coef_to_world;
    unsigned nodes, vertices;          /* what the header promises */
    unsigned decoded_nodes, decoded_vertices, depth;
} jpt_wtd_info_t;

jpt_wtd_t* jpt_wtd_open(const uint8_t* bytes, size_t size, char* problem, size_t problem_cap);
void jpt_wtd_close(jpt_wtd_t* t);
void jpt_wtd_describe(const jpt_wtd_t* t, jpt_wtd_info_t* info);
/* The surface height at a world position; 0 outside the terrain's extent. */
int jpt_wtd_height(const jpt_wtd_t* t, float x, float y, float* z);

typedef struct {
    float x, y, z; /* world metres */
} jpt_wtd_point_t;

/* A point in the terrain's own units: quad position and scaling coefficient (world z = s * coef_to_world). */
typedef struct {
    int32_t x, y, s;
} jpt_wtd_quad_t;

/* A quadtree node's square, in quad units, and the triangles inside it: indices[first .. first + count). */
typedef struct {
    int x0, y0, size;
    uint32_t first, count;
    int32_t child; /* first of four (x0,y0), (x0+h,y0), (x0+h,y0+h), (x0,y0+h), or -1 */
} jpt_wtd_mesh_node_t;

/* Every decoded vertex, triangulated without T-junctions; the same for every camera. */
typedef struct {
    jpt_wtd_point_t* points;
    jpt_wtd_quad_t* quad; /* the same points */
    uint32_t point_count;
    uint32_t* indices;
    uint32_t index_count;
    jpt_wtd_mesh_node_t* nodes;
    uint32_t node_count;
} jpt_wtd_mesh_t;

int jpt_wtd_mesh(const jpt_wtd_t* t, jpt_wtd_mesh_t* out);
/* The node with exactly this square, or -1. */
int32_t jpt_wtd_mesh_node(const jpt_wtd_mesh_t* m, int x0, int y0, int size);
void jpt_wtd_mesh_free(jpt_wtd_mesh_t* m);

#ifdef __cplusplus
}
#endif

#endif
