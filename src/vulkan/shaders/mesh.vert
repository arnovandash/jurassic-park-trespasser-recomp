#version 450

/* vs_mesh of d3d11_shaders.c: one instance per object, the colours the game lit its corners with, and a polygon facing
 * away from the eye clipped away (bBackface). Binding 2 holds the draw's constants with a stride of 0. */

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

/* The frame's vertex ring: each corner's Direct3D diffuse and specular words. */
layout(set = 0, binding = 6, std430) readonly buffer Colours {
    uvec2 words[];
} colours;

layout(location = 0) in vec3 in_point;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in uint in_corner;
layout(location = 3) in vec4 in_plane;
layout(location = 4) in vec4 in_row_x;
layout(location = 5) in vec4 in_row_y;
layout(location = 6) in vec4 in_row_z;
layout(location = 7) in vec3 in_eye;
layout(location = 8) in uint in_colour_base;
layout(location = 9) in vec4 in_proj;
layout(location = 10) in vec4 in_depth;
layout(location = 11) in uvec4 in_misc;  /* layer, fog slot, the frame's first colour in the ring */
layout(location = 12) in vec4 in_scale;  /* target pixels per legacy pixel (x, y), depth scale */

layout(location = 0) out vec4 out_diffuse;
layout(location = 1) out vec4 out_specular;
layout(location = 2) flat out vec4 out_flat_diffuse;
layout(location = 3) flat out vec4 out_flat_specular;
layout(location = 4) out vec2 out_uv;
layout(location = 5) flat out uint out_layer;
layout(location = 6) noperspective out float out_rhw;

out gl_PerVertex {
    vec4 gl_Position;
    float gl_ClipDistance[3];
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

vec4 d3d_colour(uint c) {
    return vec4((c >> 16) & 255u, (c >> 8) & 255u, c & 255u, c >> 24) / 255.0;
}

void main() {
    vec4 p = vec4(in_point, 1.0);
    float x = dot(in_row_x, p), y = dot(in_row_y, p), z = dot(in_row_z, p);
    float k = in_depth.x;
    float sxy = (x * in_proj.x + y * in_proj.y) * in_scale.x, syy = (z * in_proj.z + y * in_proj.w) * in_scale.y;
    float w = y / k;
    gl_Position = vec4(((sxy + 0.5 * y) * pc.target.z * 2.0 - y) / k, ((syy + 0.5 * y) * pc.target.w * 2.0 - y) / k,
                       (pc.draw_u.w != 0u ? 1.0 : min(1.0, in_depth.y * max(w, in_depth.z / k))) * in_scale.z, w);
    gl_ClipDistance[0] = y - in_depth.z;
    gl_ClipDistance[1] = in_depth.w - y;
    gl_ClipDistance[2] = dot(in_plane.xyz, in_eye) + in_plane.w - 0.0002;
    uvec2 c = colours.words[in_misc.z + in_colour_base + in_corner];
    vec4 diffuse = d3d_colour(c.x), specular = vec4(d3d_colour(c.y).rgb, fog_alpha(y, in_misc.y));
    out_diffuse = diffuse;
    out_flat_diffuse = diffuse;
    out_specular = specular;
    out_flat_specular = specular;
    out_uv = in_uv;
    out_layer = in_misc.x;
    out_rhw = k / max(y, 1e-6);
}
