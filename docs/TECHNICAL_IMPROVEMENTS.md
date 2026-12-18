# Technical improvements: 64-bit host, renderers, graphics and 3D

This page summarises what the port changes under the hood compared with the 1998 game, and where the work stands. The
details, measurements and test runs live in [PERFORMANCE](PERFORMANCE.md), [X64_MIGRATION](X64_MIGRATION.md),
[ARCHITECTURE](ARCHITECTURE.md) and [LINUX_PARITY](LINUX_PARITY.md).

States used below: **released** (in a published build), **in testing** (built from this repository, not yet in a
release), **experimental** (off by default, or on only in development builds, and still being validated in game).

## How the game runs

- The retail executable of each supported release (1.0.116 in English and Russian, 1.1.117 in Spanish and Brazilian
  Portuguese) is translated to C once, ahead of time, and compiled into a native program. It is not an emulator, and no guest byte is
  executed. **Released.**
- **64-bit host** (Windows AMD64 and Linux x86_64): the three lifts run inside one 4 GB guest window in a 64-bit
  process, with the game's Windows, DirectDraw, Direct3D and DirectSound calls answered by host code. Windows and Linux
  share the same sources and tests. **In testing** on Windows; the published Windows releases up to v0.1.6 use the
  32-bit host. See [X64_MIGRATION](X64_MIGRATION.md).
- Hot functions of the game have native replacements that keep the original results: span walkers (the software
  rasteriser's inner loops), the mesh point transform, the polygon occlusion pass, the polygon sort, polygon submission
  and the transformed-and-lit vertex loops. Each one falls back to the translated original when its preconditions do
  not hold.

## Renderers

- **Direct3D 11** (Windows default) and **Vulkan 1.2** (Windows and Linux) replace the game's Direct3D 5/6 path; the
  game's own software renderer remains available. **Released.**
- The game's draw calls are batched across textures and render states, scenes are joined across `EndScene` and
  `BeginScene`, and texture uploads are prepared on worker threads in row bands with generated mipmaps.
- A render thread, persistent shader and pipeline caches and Vulkan bindless textures sit behind the
  **Performance optimizations** switch. **Released**, off by default.
- Alt+Tab keeps the Direct3D device and its textures: the game's screen is no longer released and rebuilt when the
  window loses focus, since the exclusive mode it was written for is emulated. **In testing.**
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
  whether meshes stay at their most detailed level. Textures and impostors use 256 pixels instead of 128.
  **Released.**
- Fewer visible changes as you move: a held level of detail near its switching distance and a short fade when a mesh
  changes level, turns into an impostor or comes into range. **In testing.**
- **Stable terrain**: the level's full-detail terrain mesh is drawn on the GPU with the original ground textures in
  world space, in place of the game's adaptive terrain polygons, which change as the camera moves. **Experimental**,
  Direct3D 11 and Vulkan.
- **Regular transparent polygons** (leaves, fences and other colour-keyed textures) are drawn before the game's depth
  sort, with the depth buffer ordering them, which takes most of them out of the sort. **In testing.**
- **Static meshes drawn by the host**: once the game has lit a static mesh, the host projects it and draws it in one
  batch per texture through the same Direct3D device, skipping the game's per-polygon pipeline for it. A mesh with
  software-rendered polygons wholly behind it is drawn right after them, in the place the game's depth sort gives them;
  the game keeps drawing a mesh only when such a polygon reaches into its depth, and now and then while its textures
  come from a coarser level. Polygons the game has not lit yet, and meshes that turn to face the camera, are lit by the
  host each frame through the game's own light list, so they stay on this path; a surface the game has not lit at all
  takes its shading and tiling from its texture, as the game's renderer does. With Direct3D 11 each mesh is kept in
  GPU buffers in its own space, and all visible copies of it are drawn by one instanced draw per texture, with only their positions and
  the game's lighting sent each frame; Vulkan still sends the projected vertices. **Experimental**: visual parity and
  the frame-rate gain are still being measured in game.

## Where the frame time still goes

In the heaviest jungle scenes the frame is limited by the CPU, not the GPU: the GPU finishes a frame in about 3 ms,
while the translated game code spends most of a 25 ms frame preparing, lighting, sorting and submitting polygons one by
one. That is why the work in progress moves whole meshes out of the game's polygon pipeline rather than adding GPU
effects. The planned steps, in order:

1. Static meshes kept on the GPU with their lighting, so most of the scene leaves the per-polygon path, and instancing
   for repeated meshes such as trees and plants (started on Direct3D 11).
2. GPU culling of those meshes.
3. Native replacements for the game functions still costly after that.
4. Per-pixel lighting from the game's own lights, and shadow maps from its sun.

Each step keeps the original picture as its reference, is covered by tests in the official test runners on Windows and
Linux, and is listed in the release notes only after it has been validated in game.
