#ifndef TRESPASSER_D3D11_SHADERS_H
#define TRESPASSER_D3D11_SHADERS_H

#include <stddef.h>
#include <stdint.h>

enum {
    D3D11_SHADER_VS_TL,
    D3D11_SHADER_PS_FIXED,
    D3D11_SHADER_VS_QUAD,
    D3D11_SHADER_PS_FILL,
    D3D11_SHADER_PS_COPY,
    D3D11_SHADER_PS_PRESENT,
    D3D11_SHADER_PS_PACK565,
    D3D11_SHADER_PS_COPY_CPU,
    D3D11_SHADER_PS_WATER,
    D3D11_SHADER_PS_SKY,
    D3D11_SHADER_PS_COPY_RAW,
    D3D11_SHADER_VS_POLY,
    D3D11_SHADER_PS_POLY_TEXTURE,
    D3D11_SHADER_PS_POLY_BUMP,
    D3D11_SHADER_PS_FIXED_AO,
    D3D11_SHADER_PS_WATER_AO,
    D3D11_SHADER_PS_SKY_AO,
    D3D11_SHADER_VS_LIT,
    D3D11_SHADER_PS_LIT,
    D3D11_SHADER_PS_LIT_AO,
    D3D11_SHADER_PS_WATER_COMPOSITE,
    D3D11_SHADER_PS_WATER_MASK,
    D3D11_SHADER_PS_MASK_FIXED,
    D3D11_SHADER_PS_MASK_LIT,
    D3D11_SHADER_PS_MASK_SKY,
    D3D11_SHADER_PS_MASK_CPU,
    D3D11_SHADER_PS_MASK_RAW,
    D3D11_SHADER_PS_MASK_CLEAR,
    D3D11_SHADER_VS_GEOMETRY,
    D3D11_SHADER_PS_GEOMETRY,
    D3D11_SHADER_VS_TL_SHADED,
    D3D11_SHADER_VS_TERRAIN,
    D3D11_SHADER_PS_TERRAIN_MATERIAL,
    D3D11_SHADER_PS_TERRAIN_MATERIAL_AO,
    D3D11_SHADER_PS_TERRAIN_MATERIAL_MESH,
    D3D11_SHADER_PS_TERRAIN_MATERIAL_MESH_AO,
    D3D11_SHADER_VS_MESH,
    D3D11_SHADER_PS_POLY_GOURAUD,
    D3D11_SHADER_PS_COPY_CPU_DEPTH,
    D3D11_SHADER_PS_MASK_CPU_DEPTH,
    D3D11_SHADER_COUNT
};

/* Pixel shader flags; the HLSL defines the same values. */
enum {
    D3D11_PS_TEXTURED = 1,
    D3D11_PS_TEX_ALPHA = 2,
    D3D11_PS_KEY_TEST = 4,
    D3D11_PS_ALPHA_TEST = 8,
    D3D11_PS_FOG = 16,
    D3D11_PS_SPECULAR = 32,
    D3D11_PS_FLAT = 64,
    D3D11_PS_DEBUG_TEXTURE = 128,
    D3D11_PS_DEBUG_VERTEX = 256,
    D3D11_PS_DEBUG_DEPTH = 512,
    D3D11_PS_AO_CLOSED = 1024, /* ambient occlusion never darkens what this draw leaves */
    D3D11_PS_BLEND_CLEAR = 2048 /* a depth-writing source-alpha blend: a pixel that shows nothing leaves no depth or mark */
};

/* A world vertex's layer: the slice, which of the batch's texture arrays (t2 onwards), the texture's
 * D3D11_PS_TEXTURED/TEX_ALPHA/KEY_TEST flags and its sampler (s0-s3 wrap/clamp per axis, s4 the device's). The HLSL
 * decodes the same fields. */
enum {
    D3D11_WORLD_ARRAYS = 16,
    D3D11_LAYER_ARRAY_SHIFT = 16,
    D3D11_LAYER_FLAGS_SHIFT = 20,
    D3D11_LAYER_SHADED = 1 << 23, /* vs_tl_shaded computes the colours (vertex_shade.h) */
    D3D11_LAYER_ADDRESS_SHIFT = 24,
    D3D11_DEVICE_SAMPLER = 4,
    D3D11_SHADE_SLOT = 5, /* materials and the fog constants; the fog tables follow in the next slot */
    D3D11_SHADE_FOG_SLOT = 6,
    D3D11_TERRAIN_SLOT = 7, /* vs_terrain's constants */
    D3D11_MESH_SLOT = 9,    /* vs_mesh's constants */
    D3D11_MESH_COLOURS = 31 /* vs_mesh's corner colours */
};

typedef struct {
    const char* entry;
    const char* profile;
} d3d11_shader_entry_t;

typedef struct {
    int from_cache;  /* loaded, not compiled */
    int status;      /* jpt_blob_cache_status_t of the load */
    unsigned threads;
    double ms;
    size_t bytes;
    uint64_t hash;   /* of every blob, in order */
} d3d11_shader_set_result_t;

/* Builds the renderer's shader set as a device start does (from the cache at path, or compiled and saved there), then
 * releases it. source NULL is the renderer's own HLSL. For tests. */
int d3d11_shader_set_probe(const char* path, const char* source, d3d11_shader_set_result_t* out);

extern const char d3d11_shader_source[];
extern const d3d11_shader_entry_t d3d11_shader_entries[D3D11_SHADER_COUNT];
extern const char d3d11_bump_shader_source[];
extern const d3d11_shader_entry_t d3d11_bump_shader_entries[3];

#endif
