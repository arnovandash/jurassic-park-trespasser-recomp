#version 450

/* The terrain's original materials (TERRAIN-NATIVE-MATERIALS, terrain_native.c): tl.vert's world quad position finds
 * the material triangle there in the fixed grid, the triangle's own affine map samples that material's original pixels
 * at their own resolution and repeat, and the light comes apart from them, static and moving. */

layout(push_constant) uniform Push {
    vec4 target;
    uvec4 draw_u; /* x=flags, y=blend_mode, z=alpha_func, w=pad */
    vec4 fog_color;
    vec4 fx_water;
    vec4 fx_sky;
    vec4 fx_extra;
    vec4 fx_water3;
} pc;

layout(set = 0, binding = 0) uniform usampler2D tm_map;
layout(set = 0, binding = 1) uniform usampler2D tm_indices;
layout(set = 0, binding = 2) uniform sampler2D tm_tris;
layout(set = 0, binding = 3) uniform sampler2DArray tm_materials;
layout(set = 0, binding = 4) uniform sampler2D tm_base;
layout(set = 0, binding = 7) uniform sampler2D tm_light;
layout(set = 0, binding = 6) uniform TerrainMaterials {
    vec4 grid;   /* the square's corner x and y, 1 / span, 1 / cell */
    vec4 base;   /* u scale, v scale, u offset, v offset */
    vec4 params; /* bin side - 1, has base */
    vec4 rows[8];
} tm;

layout(location = 0) in vec4 in_diffuse;
layout(location = 1) in vec4 in_specular;
layout(location = 2) flat in vec4 in_flat_diffuse;
layout(location = 3) flat in vec4 in_flat_specular;
layout(location = 4) in vec2 in_uv;
layout(location = 5) flat in uint in_layer;
layout(location = 6) noperspective in float in_rhw;

layout(location = 0) out vec4 out_color;

const uint F_FOG = 16u;

float tm_row(uint i) { return tm.rows[i >> 2][i & 3u]; }

float tm_brightness(float level) {
    uint lo = uint(floor(level));
    uint hi = lo < 31u ? lo + 1u : 31u;
    return mix(tm_row(lo), tm_row(hi), clamp(level - float(lo), 0.0, 1.0));
}

bool tm_edge(vec2 a, vec2 b, vec2 p) {
    bool owns = a.y < b.y || (a.y == b.y && a.x < b.x);
    vec2 d = owns ? b - a : a - b;
    vec2 v = p - (owns ? a : b);
    float e = d.x * v.y - d.y * v.x;
    return owns ? e >= 0.0 : e < 0.0;
}

/* The game reads the nearest texel, so a texture used once never shows its opposite edge: filtering stays `inset`
 * inside the tile on the axes that do not repeat. */
vec2 tm_tile(vec2 uv, vec2 tile, float axes, float inset) {
    vec2 held = clamp(uv, tile + inset, tile + 1.0 - inset);
    uint bits = uint(axes);
    return vec2((bits & 1u) != 0u ? held.x : uv.x, (bits & 2u) != 0u ? held.y : uv.y);
}

void main() {
    vec2 world = in_uv;
    vec2 ddxw = dFdx(world), ddyw = dFdy(world);
    ivec2 at = ivec2(clamp(floor((world - tm.grid.xy) * tm.grid.w), vec2(0.0), tm.params.xx));
    uint first = texelFetch(tm_map, at, 0).r;
    uint end = texelFetch(tm_map, at + ivec2(1, 0), 0).r;
    vec2 light = texture(tm_light, (world - tm.grid.xy) * tm.grid.z).rg;
    float bright = tm_brightness(clamp(light.x - light.y, 0.0, 1.0) * 31.0);
    vec3 c = vec3(0.0);
    float left = 1.0;
    float side = float(textureSize(tm_materials, 0).x);
    for (uint k = first; k < end && left > 0.0; ++k) {
        int id = int(texelFetch(tm_indices, ivec2(int(k & 1023u), int(k >> 10)), 0).r);
        vec4 ab = texelFetch(tm_tris, ivec2(2, id), 0);
        vec4 last = texelFetch(tm_tris, ivec2(3, id), 0);
        vec2 p = last.xy;
        if (!tm_edge(ab.xy, ab.zw, world) || !tm_edge(ab.zw, p, world) || !tm_edge(p, ab.xy, world)) continue;
        vec4 a = texelFetch(tm_tris, ivec2(0, id), 0);
        vec4 b = texelFetch(tm_tris, ivec2(1, id), 0);
        vec2 dx = a.xw, dy = vec2(a.y, b.x);
        vec2 uv = dx * world.x + dy * world.y + vec2(a.z, b.y);
        vec2 gx = dx * ddxw.x + dy * ddxw.y;
        vec2 gy = dx * ddyw.x + dy * ddyw.y;
        float lod = 0.5 * log2(max(max(dot(gx, gx), dot(gy, gy)) * side * side, 1.0));
        vec2 mipped = tm_tile(uv, last.zw, b.w, min(0.5 * exp2(ceil(lod)) / side, 0.5));
        vec4 layer = textureGrad(tm_materials, vec3(mipped, b.z), gx, gy);
        /* Coverage stays at the original texels: mip-filtered alpha would reveal lower layers with distance. */
        vec4 raw = textureLod(tm_materials, vec3(tm_tile(uv, last.zw, b.w, 0.5 / side), b.z), 0.0);
        vec3 rgb = layer.a > 2e-3 ? layer.rgb / layer.a : raw.rgb / max(raw.a, 1e-5);
        c += rgb * raw.a * left;
        left *= 1.0 - raw.a;
    }
    if (left > 0.0 && tm.params.y > 0.5) {
        vec2 uv = world * tm.base.xy + tm.base.zw;
        c += textureGrad(tm_base, uv, ddxw * tm.base.xy, ddyw * tm.base.xy).rgb * left;
    }
    c *= bright;
    if ((pc.draw_u.x & F_FOG) != 0u) c = mix(pc.fog_color.rgb, c, clamp(in_specular.a, 0.0, 1.0));
    out_color = vec4(clamp(c, 0.0, 1.0), 1.0);
}
