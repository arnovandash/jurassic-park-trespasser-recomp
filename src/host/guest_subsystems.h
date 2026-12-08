/* Coarse subsystems of the game's code by guest address (Build 116), from the RTTI classes' method addresses: the linker
 * kept the game's module order. Shared by the x86 sampling profile (guest_profile.c) and the 64-bit host's
 * (linux_guest_profile.c). */
#ifndef JPT_GUEST_SUBSYSTEMS_H
#define JPT_GUEST_SUBSYSTEMS_H

#include <stdint.h>
#include <string.h>

static const struct {
    uint32_t start;
    const char* name;
} k_ranges[] = {
    { 0x00401000u, "UI/app" },          { 0x00419000u, "AI" },
    { 0x00436000u, "audio" },           { 0x0043E000u, "player/animation" },
    { 0x00465000u, "triggers/actions" }, { 0x00476000u, "partitions/scene" },
    { 0x0047C000u, "terrain" },         { 0x00488000u, "shapes/meshes" },
    { 0x00492000u, "terrain" },         { 0x004A2700u, "partitions/scene" },
    { 0x004A6E00u, "visibility/clipping" }, { 0x004A8900u, "texture paging" },
    { 0x004AA000u, "loader/values" },   { 0x004B7000u, "renderer setup" },
    { 0x004CF000u, "physics: system step" },
    { 0x004D2490u, "physics: object info, magnets" },
    { 0x004D8460u, "physics: player info" },
    { 0x004D9D10u, "physics: rigid boxes" },
    { 0x004DDEB4u, "physics: broad phase" },
    { 0x004E2470u, "physics: foot contacts" },
    { 0x004E85A0u, "physics: box-box contacts" },
    { 0x004EF610u, "physics: rigid integration" },
    { 0x004F01D0u, "physics: skeletons" },
    { 0x004F17F0u, "physics: bipeds" },
    { 0x004F34A0u, "physics: quadrupeds" },
    { 0x004F3900u, "physics: humans, pelvis IDOF" },
    { 0x004F71E0u, "physics: compound bodies, arms" },
    { 0x00503000u, "raster backend" },
    { 0x0050F000u, "D3D rasters/texture memory" }, { 0x00516700u, "shapes/meshes" },
    { 0x0051C000u, "render pipeline" }, { 0x00544000u, "image cache" },
    { 0x00549000u, "rasteriser primitives" }, { 0x005F5000u, "system/paging" },
    { 0x00600000u, "world/entities" },  { 0x0060F000u, "water" },
    { 0x00611000u, "world/entities" },  { 0x00624A00u, "scene render" },
    { 0x00626B70u, "C runtime" },       { 0x006271A0u, "triggers/actions" },
    { 0x00631600u, "visibility/clipping" }, { 0x00636F80u, "water" },
    { 0x00639200u, "other" },           { 0x0063B000u, "game native code" },
};
#define RANGE_COUNT (sizeof k_ranges / sizeof k_ranges[0])

static inline unsigned guest_subsystem_range(uint32_t va) {
    unsigned i = 0;
    while (i + 1 < RANGE_COUNT && k_ranges[i + 1].start <= va) i++;
    return i;
}

/* The work groups the performance rounds report, from a subsystem's name. Matrix and vertex work sits inside the
 * geometry ranges: the address alone cannot tell them apart. */
static inline const char* guest_subsystem_group(const char* range) {
    static const struct {
        const char* range;
        const char* group;
    } map[] = { { "shapes/meshes", "geometry" },
                { "partitions/scene", "geometry" },
                { "render pipeline", "geometry" },
                { "scene render", "geometry" },
                { "renderer setup", "geometry" },
                { "visibility/clipping", "visibility and clipping" },
                { "texture paging", "texture handling" },
                { "D3D rasters/texture memory", "texture handling" },
                { "image cache", "impostor generation" },
                { "terrain", "terrain" },
                { "physics: broad phase", "collision" },
                { "physics: foot contacts", "collision" },
                { "physics: box-box contacts", "collision" },
                { "raster backend", "software rasterization" },
                { "rasteriser primitives", "software rasterization" },
                { "game native code", "software rasterization" },
                { "C runtime", "C runtime and floating point" },
                { "water", "water" },
                { "AI", "AI" },
                { "audio", "audio" },
                { "player/animation", "animation" },
                { "triggers/actions", "objects and triggers" },
                { "world/entities", "objects and triggers" },
                { "loader/values", "objects and triggers" } };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (!strcmp(range, map[i].range)) return map[i].group;
    return !strncmp(range, "physics", 7) ? "physics" : "other";
}

#endif
