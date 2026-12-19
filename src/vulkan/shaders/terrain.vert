#version 450

/* The terrain mesh (stable_terrain.c): the guest's terrain batch vertex for vertex (sub_005203F0, sub_0055D8B0), in
 * clip space so that the GPU clips at the camera's near and far planes as the guest clips its polygons, and at a
 * redrawn fan's edges. The range's constants come as one instance of binding 1. */

layout(push_constant) uniform Push {
    vec4 target;
    uvec4 draw_u;
    vec4 fog_color;
    vec4 fx_water;
    vec4 fx_sky;
    vec4 fx_extra;
    vec4 fx_water3;
} pc;

layout(set = 0, binding = 5, std430) readonly buffer Fog {
    vec4 params[16];
    float tables[16 * 1024];
} fog;

layout(location = 0) in vec3 in_quad;
layout(location = 1) in vec4 in_row_x;
layout(location = 2) in vec4 in_row_y;
layout(location = 3) in vec4 in_row_z;
layout(location = 4) in vec4 in_proj;  /* x scale, x centre (with offset), y scale, y centre (with offset), legacy pixels */
layout(location = 5) in vec4 in_depth; /* rhw numerator, depth cap, near y, far y */
layout(location = 6) in vec4 in_uv;
layout(location = 7) in uvec4 in_misc; /* layer, fog slot, target pixels per legacy pixel (x, y) as float bits */
layout(location = 8) in vec4 in_edges[6]; /* camera-space clip planes over (x, z, y, 1) */
layout(location = 14) in vec4 in_extra;   /* depth scale */

layout(location = 0) out vec4 out_diffuse;
layout(location = 1) out vec4 out_specular;
layout(location = 2) flat out vec4 out_flat_diffuse;
layout(location = 3) flat out vec4 out_flat_specular;
layout(location = 4) out vec2 out_uv;
layout(location = 5) flat out uint out_layer;
layout(location = 6) noperspective out float out_rhw;

out gl_PerVertex {
    vec4 gl_Position;
    float gl_ClipDistance[8];
};

float fog_alpha(float depth, uint slot) {
    if (slot == 0xFFFFFFFFu) return 1.0;
    uint base = slot * 1024u;
    float at = max(depth * 1024.0, 0.0);
    uint i = uint(at);
    float value = fog.tables[base + 1023u];
    if (i < 1023u) {
        float low = fog.tables[base + i];
        value = (fog.tables[base + i + 1u] - low) * (at - float(i)) + low;
    }
    vec4 p = fog.params[slot];
    float factor = p.x - value * p.y;
    uint bits = floatBitsToUint(factor);
    if ((bits & 0x80000000u) != 0u) return 0.0;
    if (bits >= floatBitsToUint(p.z)) return 1.0;
    return float(uint(factor * p.w)) / 255.0;
}

void main() {
    vec4 q = vec4(in_quad, 1.0);
    float x = dot(in_row_x, q), y = dot(in_row_y, q), z = dot(in_row_z, q);
    float k = in_depth.x;
    vec2 scale = uintBitsToFloat(in_misc.zw);
    /* sx * y and sy * y in target pixels, then tl.vert's mapping multiplied through by w = y / k. */
    float sxy = (x * in_proj.x + y * in_proj.y) * scale.x, syy = (z * in_proj.z + y * in_proj.w) * scale.y;
    float w = y / k;
    gl_Position = vec4(((sxy + 0.5 * y) * pc.target.z * 2.0 - y) / k, ((syy + 0.5 * y) * pc.target.w * 2.0 - y) / k,
                       (pc.draw_u.w != 0u ? 1.0 : min(1.0, in_depth.y * max(w, in_depth.z / k))) * in_extra.x, w);
    gl_ClipDistance[0] = y - in_depth.z;
    gl_ClipDistance[1] = in_depth.w - y;
    vec4 c = vec4(x, z, y, 1.0);
    for (int i = 0; i < 6; ++i) gl_ClipDistance[2 + i] = dot(in_edges[i], c);
    vec4 white = vec4(1.0), specular = vec4(0.0, 0.0, 0.0, fog_alpha(y, in_misc.y));
    out_diffuse = white;
    out_flat_diffuse = white;
    out_specular = specular;
    out_flat_specular = specular;
    out_uv = vec2(in_quad.x * in_uv.x + in_uv.y, in_quad.y * in_uv.z + in_uv.w);
    out_layer = in_misc.x;
    out_rhw = k / max(y, 1e-6);
}
