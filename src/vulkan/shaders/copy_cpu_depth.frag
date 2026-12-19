#version 450

layout(push_constant) uniform PassPush {
    vec4 pass_rect;
    vec4 pass_uv;
    vec4 pass_color;
    vec4 pass_params;
} pc;

layout(set = 0, binding = 0) uniform sampler2D tex0;

layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

// Software polygon pixels with their own depth (tsync_depth_pack): depth code << 16 | RGB565, 0 for none.
void main() {
    uvec4 k = uvec4(texture(tex0, in_uv) * 255.0 + 0.5);
    uint code = (k.a << 8) | k.r;
    uint pixel = (k.g << 8) | k.b;
    if (code == 0u) discard;
    uvec3 c = uvec3(pixel >> 11, (pixel >> 5) & 63u, pixel & 31u);
    c = uvec3((c.r << 3) | (c.r >> 2), (c.g << 2) | (c.g >> 4), (c.b << 3) | (c.b >> 2));
    out_color = vec4(vec3(c) / 255.0, 1.0);
    gl_FragDepth = code == 0xFFFFu ? 1.0 : uintBitsToFloat((code << 12) + 0x2F800000u);
}
