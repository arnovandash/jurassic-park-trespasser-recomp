#version 450

/* tl.vert for shaded polygons: vertex_shade_expand (vertex_shade.c) computes the same colours on the processor. */

layout(push_constant) uniform Push {
    vec4 target;
    uvec4 draw_u;
    vec4 fog_color;
    vec4 fx_water;
    vec4 fx_sky;
    vec4 fx_extra;
    vec4 fx_water3;
} pc;

layout(set = 0, binding = 4, std140) uniform Shade {
    uvec4 materials[1024];
} shade;

layout(set = 0, binding = 5, std430) readonly buffer Fog {
    vec4 params[16];
    float tables[16 * 1024];
} fog;

layout(location = 0) in vec4 in_pos;
layout(location = 3) in vec2 in_uv;
layout(location = 4) in uint in_layer;
layout(location = 5) in uvec2 in_words;

layout(location = 0) out vec4 out_diffuse;
layout(location = 1) out vec4 out_specular;
layout(location = 2) flat out vec4 out_flat_diffuse;
layout(location = 3) flat out vec4 out_flat_specular;
layout(location = 4) out vec2 out_uv;
layout(location = 5) flat out uint out_layer;
layout(location = 6) noperspective out float out_rhw;

/* (float)(byte * scale + 0.5) truncated, in integers: exact for scales in [0, 1]. */
uvec3 shade_channels(uint rgb, uint bits) {
    uint e = bits >> 23;
    if (e < 118u) return uvec3(0u);
    uvec3 p = uvec3(rgb & 255u, (rgb >> 8) & 255u, (rgb >> 16) & 255u) * ((bits & 0x7FFFFFu) | 0x800000u);
    uint s = 150u - e;
    if (s >= 32u) return uvec3(greaterThanEqual(p, uvec3(0x7FFFFF80u)));
    uvec3 q = p >> s, r = p & uvec3((1u << s) - 1u);
    ivec3 lift = ivec3(int(s) - 24) + findMSB(q);
    uvec3 slack = mix(uvec3(0u), uvec3(1u) << uvec3(lift & 31), greaterThanEqual(lift, ivec3(0)));
    return q + uvec3(greaterThanEqual(r, uvec3(1u << (s - 1u)) - slack));
}

uint fog_alpha(uint word, uint slot) {
    uint q = (word >> 24) << 13 | ((word >> 10) & 0x1FFFu), i = q >> 11, base = slot * 1024u;
    vec4 p = fog.params[slot];
    float value;
    if (i < 1023u) {
        float low = fog.tables[base + i];
        value = (fog.tables[base + i + 1u] - low) * (float(q & 2047u) * (1.0 / 2048.0)) + low;
    } else {
        value = fog.tables[base + 1023u];
    }
    float factor = p.x - value * p.y;
    uint bits = floatBitsToUint(factor);
    if ((bits & 0x80000000u) != 0u) return 0u;
    if (bits >= floatBitsToUint(p.z)) return 255u;
    return uint(factor * p.w);
}

/* As d3d11_shaders.c's clip_depth, where the device can limit depth per pixel. */
float clip_depth(vec2 zw, float w) {
    return pc.draw_u.w != 0u && zw.x >= 0.9899 && zw.y > zw.x ? zw.x / 0.99 : clamp(zw.x, 0.0, 1.0) * w;
}

void main() {
    float w = in_pos.w > 1e-20 ? 1.0 / in_pos.w : 1.0;
    vec2 ndc = vec2(
        (in_pos.x + 0.5) * pc.target.z * 2.0 - 1.0,
        (in_pos.y + 0.5) * pc.target.w * 2.0 - 1.0
    );
    gl_Position = vec4(ndc * w, clip_depth(in_pos.zw, w), w);

    uvec4 material = shade.materials[in_words.y & 1023u];
    precise float rest = 1.0 - uintBitsToFloat(in_words.x);
    uvec3 near_part = shade_channels(material.x, in_words.x);
    uvec3 colour, shine = uvec3(0u);
    if ((in_words.y & 0x800000u) != 0u) {
        colour = shade_channels(material.x, floatBitsToUint(rest));
        shine = near_part;
    } else {
        colour = min(shade_channels(material.y, floatBitsToUint(rest)) + near_part, uvec3(255u));
    }
    vec4 diffuse = vec4(vec3(colour.zyx), 0.0) / 255.0;
    vec4 specular = vec4(vec3(shine.zyx), float(fog_alpha(in_words.y, material.z & 15u))) / 255.0;

    out_diffuse = diffuse;
    out_flat_diffuse = diffuse;
    out_specular = specular;
    out_flat_specular = specular;
    out_uv = in_uv;
    out_layer = in_layer;
    out_rhw = in_pos.w;
}
