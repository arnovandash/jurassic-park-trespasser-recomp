# Technical improvements: 64-bit host, renderers, graphics and 3D

This page summarises what the port changes under the hood compared with the 1998 game, and where the work stands. The
details, measurements and test runs live in [PERFORMANCE](PERFORMANCE.md), [X64_MIGRATION](X64_MIGRATION.md),
[ARCHITECTURE](ARCHITECTURE.md) and [LINUX_PARITY](LINUX_PARITY.md).

States used below: **released** (in a published build up to v0.1.6), **v0.1.7** (on by default in the v0.1.7 release
prepared from this source, played by the maintainer during development unless noted), **experimental** (off by default,
or on only in development builds, and still being validated in game).

## How the game runs

- The retail executable of each supported release (1.0.116 in English and Russian, 1.1.117 in Spanish and Brazilian
  Portuguese) is translated to C once, ahead of time, and compiled into a native program. It is not an emulator, and no guest byte is
  executed. **Released.**
- **64-bit host** (Windows AMD64 and Linux x86_64): the three lifts run inside one 4 GB guest window in a 64-bit
  process, with the game's Windows, DirectDraw, Direct3D and DirectSound calls answered by host code. Windows and Linux
  share the same sources and tests. **v0.1.7** on Windows; the Windows releases up to v0.1.6 used the 32-bit host.
  See [X64_MIGRATION](X64_MIGRATION.md).
- Hot functions of the game have native replacements that keep the original results: span walkers (the software
  rasteriser's inner loops), the mesh point transform, the polygon occlusion pass, the polygon sort, polygon submission
  and the transformed-and-lit vertex loops. Each one falls back to the translated original when its preconditions do
  not hold.

## Renderers

- **Direct3D 11** (Windows default) and **Vulkan 1.2** (Windows and Linux) replace the game's Direct3D 5/6 path; the
  game's own software renderer remains available. **Released.**
- The game's draw calls are batched across textures and render states, scenes are joined across `EndScene` and
  `BeginScene`, and texture uploads are prepared on worker threads in row bands with generated mipmaps.
- A render thread, persistent shader and pipeline caches and Vulkan bindless textures are always
  on where the card and driver support them. **Released** as an option that was off by default; always on in **v0.1.7**.
- Alt+Tab keeps the Direct3D device and its textures: the game's screen is no longer released and rebuilt when the
  window loses focus, since the exclusive mode it was written for is emulated. **v0.1.7.**
- Software polygons the game still rasterises itself (perspective-textured, bump-mapped and Gouraud-lit) are drawn by
  the GPU from the game's own texels, colour tables and lighting steps, instead of being written on the CPU into a
  locked screen (1.0.116 only). **v0.1.7**, not confirmed in play on its own.
- Those polygons, and the ones still written by the CPU, are tested against the depth of the 3D scene, so an object drawn
  by the game's software path (some vehicles and dinosaurs) no longer shows through the trees or hills in front of it.
  **v0.1.7.**
- Walls, pipes and ground within a few centimetres of the camera no longer let what is behind them show through: the depth
  limit the game applies to each corner of a polygon is applied to each pixel, in every level. **v0.1.7.**
- The scene the game draws when its window is uncovered (Alt+Tab, a screenshot tool) is discarded before the next frame,
  instead of being drawn over. **v0.1.7.**
- Frame telemetry: the log and the F6 overlay report frame times, draw calls, uploads, GPU time and the guest code's
  hottest functions, so two builds can be compared on the same route.

## Graphics

All of these keep the game's own textures and files; nothing on the disc is changed. **Released** unless marked.

- Native render resolution up to 4K and custom sizes, Hor+ widescreen and true ultrawide (21:9 and 32:9) on Windows,
  field of view from 60 to 110 degrees.
- Anisotropic filtering up to 16x, MSAA up to 8x, generated mipmaps, and a Nearest (Unfiltered) option.
- Ambient occlusion (Off to Ultra) that respects the fog, water refraction, an enhanced sky, and switches for the
  original fog and shadows.
- A texture cache grown from 24 MB to 96 MB, with uploads timed so new scenery receives its textures sooner.
- HD front end, loading screens and videos rebuilt at the screen's resolution from the game's own art.

## 3D world

- **World Detail** (Standard, High, Maximum): how far real 3D models are kept before they turn into flat impostors, and
  whether meshes stay at their most detailed level. Textures and impostors use 256 pixels instead of 128. With
  Direct3D 11 and Vulkan, Standard keeps objects 3D and their models as High does, for less pop-in.
  **Released.**
- Fewer objects blinking at their culling distance: an object drawn in the last frame stays drawn a little farther
  (hysteresis). **v0.1.7.**
- **Stable terrain**: the level's full-detail terrain mesh is drawn on the GPU with the original ground textures in
  world space, in place of the game's adaptive terrain polygons, which change as the camera moves. On by
  default with Direct3D 11 and Vulkan. **v0.1.7.**
- With that mesh on screen, the game prepares only the ground its moving shadows touch, instead of every terrain polygon
  in view. **v0.1.7**, not measured in game on its own.
- The renderer's walk over the scene's objects (distance, camera and occluder tests) is native code with the same results.
  **v0.1.7**, not measured in game on its own.
- **Regular transparent polygons** (leaves, fences and other colour-keyed textures) are drawn before the game's depth
  sort, with the depth buffer ordering them, which takes most of them out of the sort. **v0.1.7.**
- **Static and movable meshes drawn by the host**: once the game has lit a mesh, the host projects it and draws it in one
  batch per texture through the same Direct3D device, skipping the game's per-polygon pipeline for it. Movable objects
  (vehicles, crates, doors and other physics objects) are lit again through the game's light list whenever they move
  or turn, so a large object nearby no longer goes through the per-polygon pipeline every frame. A mesh with
  software-rendered polygons wholly behind it is drawn right after them, in the place the game's depth sort gives them;
  the game keeps drawing a mesh only when such a polygon reaches into the depth of one of the mesh's own visible
  polygons (not merely into the depth range of a large object as a whole). The host draws each texture from the finest
  level the card holds, filtered by the GPU's own mipmaps, and the game's own draws of those textures use the same
  level, so a mesh looks the same whichever of the two draws it; when the game's mipmap choice asks for a finer level
  than the card holds, the game draws the mesh and loads it, and is asked again while the level is still missing. The host
  only starts taking a frame's meshes once the game has added polygons of its own to that frame, because the game leaves an
  empty frame before the point where the host draws. Meshes drawn after software polygons cut out their
  transparent texels as the other host-drawn meshes do, so a leaf edge never keeps the sky's colour. Polygons the game has not lit yet, and meshes that turn to face the camera, are lit by the
  host each frame through the game's own light list, so they stay on this path; a surface the game has not lit at all
  takes its shading and tiling from its texture, as the game's renderer does. The game repeats a whole texture as soon as
  one polygon needs it, and texture filtering then drew thin lines along the edges of leaves on other polygons, from the
  opposite side of the picture; the host repeats a transparent texture only on the polygons and axes that do. Each mesh is kept in
  GPU buffers in its own space, and all visible copies of it are drawn by one instanced draw per texture, with only their positions and
  the game's lighting sent each frame, with Direct3D 11 and Vulkan (a Vulkan card without clip distances still gets the projected
  vertices). **v0.1.7**: the picture was approved by the maintainer on Direct3D 11 and Vulkan (Windows); the gains
  recorded in [PERFORMANCE](PERFORMANCE.md) are development runs, not a comparison with v0.1.6.

## Where the frame time still goes

In the heaviest jungle scenes the frame is limited by the CPU, not the GPU: the GPU finishes a frame in about 3 ms,
while the translated game code spends most of a 25 ms frame preparing, lighting, sorting and submitting polygons one by
one. That is why the work in progress moves whole meshes out of the game's polygon pipeline rather than adding GPU
effects. The steps, in order:

1. Static and movable meshes kept on the GPU with their lighting, so most of the scene leaves the per-polygon path, and
   instancing for repeated meshes such as trees and plants (**v0.1.7**, Direct3D 11 and Vulkan).
2. GPU culling of those meshes.
3. Native replacements for the game functions still costly after that.
4. Per-pixel lighting from the game's own lights, and shadow maps from its sun.

Each step keeps the original picture as its reference, is covered by tests in the official test runners on Windows and
Linux, and is listed in the release notes only after it has been validated in game.
