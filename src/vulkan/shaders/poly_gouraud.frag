#version 450

layout(set = 0, binding = 0) uniform Poly {
    vec4 xy[32];
    vec4 u;
    vec4 v;
    vec4 w;
    vec4 origin;
    vec4 size;
    vec4 clamp_range;
    uvec4 tex;
    uvec4 lut;
    uvec4 bump;
    vec4 shade[72];
    uvec4 shade_info;
} p;

layout(set = 0, binding = 1) readonly buffer Texels { uint data[]; } texels;
layout(set = 0, binding = 4) readonly buffer ShadeClut { uint data[]; } shade_clut;

layout(location = 0) out vec4 out_color;

uint texel_byte(uint i) { return (texels.data[i >> 2] >> ((i & 3u) * 8u)) & 255u; }
uint clut_entry(uint i) { return (shade_clut.data[i >> 1] >> ((i & 1u) * 16u)) & 65535u; }

uint poly_index(vec2 q) {
    float w = p.w.x + p.w.y * q.x + p.w.z * q.y;
    float u = (p.u.x + p.u.y * q.x + p.u.z * q.y) / w;
    float v = (p.v.x + p.v.y * q.x + p.v.z * q.y) / w;
    bool clamped = p.clamp_range.w != 0.0;
    if (clamped) {
        u = clamp(u, p.clamp_range.x, p.clamp_range.y);
        v = clamp(v, p.clamp_range.x, p.clamp_range.z);
    }
    int iu = int(floor(u));
    int iv = int(floor(v));
    uint row = clamped ? uint(iv) * p.tex.y : uint(iv) << 9;
    return (row + (uint(iu) & p.tex.z)) & p.tex.w;
}

// The CLUT row of the trapezoid holding the pixel, else the nearest one (tgpu_shade_row).
uint shade_row(vec2 q) {
    uint pick = 0u;
    float best = 3.0e38;
    for (uint k = 0u; k < p.shade_info.x; k++) {
        vec4 a = p.shade[k * 3u];
        vec4 b = p.shade[k * 3u + 1u];
        float t = a.y > a.x ? clamp((q.y - a.x) / (a.y - a.x), 0.0, 1.0) : 0.0;
        float l = a.z + (a.w - a.z) * t;
        float r = b.x + (b.y - b.x) * t;
        float d = max(max(max(a.x - q.y, q.y - a.y), max(l - q.x, q.x - (r - 1.0))), 0.0);
        if (d < best) {
            best = d;
            pick = k;
        }
    }
    vec4 c = p.shade[pick * 3u + 2u];
    return uint(clamp(floor(c.x + c.y * q.x + c.z * q.y), 0.0, float(p.shade_info.y)));
}

vec4 poly_color(uint pixel) {
    uvec3 c = uvec3(pixel >> 11, (pixel >> 5) & 63u, pixel & 31u);
    c = uvec3((c.r << 3) | (c.r >> 2), (c.g << 2) | (c.g >> 4), (c.b << 3) | (c.b >> 2));
    return vec4(vec3(c) / 255.0, 1.0);
}

void main() {
    vec2 q = floor(gl_FragCoord.xy * p.size.zw) - p.origin.xy;
    uint texel = texel_byte(p.tex.x + poly_index(q));
    out_color = poly_color(clut_entry(p.shade_info.z + shade_row(q) * 256u + texel));
}
