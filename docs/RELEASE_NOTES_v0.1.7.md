# Jurassic Park: Trespasser Recompiled v0.1.7 - Native 64-bit, Graphics & Performance Update

**v0.1.7 - Native 64-bit, Graphics & Performance Update.** The Windows program is now native 64-bit, and much of the work the 1998 engine did on the processor, one polygon at a time, now runs on the graphics card: the game's objects and its terrain are drawn from GPU buffers with Direct3D 11 and Vulkan, the ground no longer changes shape as you move, and the rasteriser crash of issues #9 and #10 is fixed. Custom levels get their own menus and loading screens, Trespasser CE dinosaurs can jump and die as their authors set up, and the launcher can start every session with cheats.

**No game files are included.** You need your own legally obtained copy of *Jurassic Park: Trespasser*: a disc image, a copy of the disc, or an existing installation. The launcher reads it, verifies it and installs the game beside the program.

## Introduction

v0.1.7 is an update to [v0.1.6](https://github.com/saulob/jurassic-park-trespasser-recomp/blob/main/docs/RELEASE_NOTES_v0.1.6.md). Everything in the earlier notes still applies and is not repeated here.

This is more than a 64-bit recompilation. The game still runs its own logic, physics and AI from the retail code, but the expensive part of every frame (preparing, lighting, sorting and submitting thousands of polygons one by one) is largely taken over by the host and the graphics card, with the game's own textures, lighting and draw order as the reference. In the heaviest scenes the frame was limited by the processor while the graphics card sat mostly idle; this release moves that balance.

Windows (x64) is the primary platform. The Linux x86_64 AppImage remains experimental and shares the new 64-bit host, but this release has not been played on Linux, and the Steam Deck has not been validated on physical hardware. What was tested, and how, is listed under [Testing](#testing).

## Highlights

- **Native 64-bit Windows program.** One AMD64 program runs all four supported game versions, with Direct3D 11, Vulkan and the software renderer. No 32-bit code runs in it.
- **Meshes on the GPU.** Static and movable objects (trees, buildings, vehicles, crates, doors) are kept in GPU buffers, lit through the game's own lights and drawn with one instanced draw per texture, with Direct3D 11 and Vulkan.
- **Stable terrain.** The level's full-detail terrain is drawn on the GPU with the original ground textures, in place of the adaptive terrain that shifted as the camera moved. Terrain pages no longer flicker and dinosaurs no longer show through hills.
- **Fewer CPU-only paths.** Software-rasterised polygons are depth-tested against the 3D scene, walls right in front of the camera no longer show what is behind them, and Alt+Tab keeps the game's screen and textures instead of rebuilding them.
- **Defects of the original game fixed**: thin lines around palm leaves, ground that changes shape as you walk, objects showing through what is in front of them and more, listed under [Fixes to the Original Game](#fixes-to-the-original-game).
- **Crash fix for issues [#9](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/9) and [#10](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/10)**: the bump-mapped rasteriser could write one pixel before the screen buffer.
- **Custom levels**: loading crashes fixed (JPT-QDXC43), package menus and loading screens drawn by the game, objective navigation for package maps, and Trespasser CE's ActJump and ActDie.
- **Launcher cheats**, including Noclip, Stealth Mode and Fly / Free Camera, all Off by default.
- **Automatic upgrade from v0.1.6.** The updater of the 32-bit releases finds this release and moves the installation to the 64-bit program, keeping the installed game, saves, settings, custom levels and logs.

## Supported Game Versions and Languages

The four supported game versions and the seven interface languages are unchanged.

| Release | Version | Windows | Linux |
|---|---|---|---|
| English retail (UK and US) | 1.0.116 | Yes | Yes |
| Russian Fargus | 1.0.116 | Yes | Yes |
| Spanish | 1.1.117 | Yes | Yes |
| Brazilian Portuguese | 1.1.117 | Yes | Yes |

Both platforms carry the same three lifted builds: `lift116` (English and Russian Fargus 1.0.116), `lift_es117` (Spanish 1.1.117) and `lift_ptbr117` (Brazilian Portuguese 1.1.117). The installed version selects one; a version the program does not recognise is not started.

## Native Windows 64-bit

- **The same host as Linux.** The Windows program is the 64-bit host the Linux build already used, built with clang-cl. The 32-bit game lives in a 4 GB window of the program's own memory, and its Windows, DirectDraw, Direct3D and DirectSound calls are answered by the host. Game addresses stay 32-bit; host pointers are never stored in them.
- **No machine code of the game runs.** The self-modifying rasteriser section (`SelfMod`), which the 32-bit releases ran as the original machine code, is recompiled C in this program. DEP is always on for a 64-bit process, so the DEP checks and entry traps that v0.1.6 needed on some machines are gone.
- **A game call the host does not answer stops the game** with `HLE missing: module!function` in the log instead of running on. The calls in that state are not reached by the game in any of the automated runs ([X64_MIGRATION](X64_MIGRATION.md)).
- **Videos** are decoded by a pinned, LGPL-only FFmpeg build linked into the program; `SMACKW32.DLL` from the disc is no longer loaded.
- **Crash reports** keep the text report in the log and write a minidump beside it. Nothing is uploaded.
- **Requirements.** 64-bit Windows 10 version 1903 or later, or Windows 11. 1903 is needed for the UTF-8 code page the program declares for file names. The x64 Microsoft Visual C++ runtime ships beside the program (`vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll`, `msvcp140_2.dll`).
- **Same settings and data.** The 64-bit program reads the same `user_data\launcher\trespasser.ini`, `user_data\saves` (including the game's registry store) and custom levels as the 32-bit releases.

The 32-bit host stays in the source as a reference build and is not published.

## Performance Improvements

The frame time in the heaviest scenes was spent by the processor in the game's per-polygon pipeline, not by the graphics card. This release moves that work out of the guest code:

- **Meshes and terrain on the GPU** (next section): most of a scene's polygons no longer go through the game's preparation, lighting, sorting and `DrawPrimitive` calls one by one.
- **Native replacements** of the game's hottest functions, with the original results: the software rasteriser's span walkers, the mesh point transform, the polygon occlusion pass, the polygon sort, polygon submission, the transformed-and-lit vertex loops, the walk over the scene's partitions and the terrain triangle list. Each falls back to the recompiled original when its preconditions do not hold.
- **Polygon colours and fog in the vertex shader**, read from the game's own tables.
- **A replay thread** that submits the frame's draws to the renderer while the game prepares the next ones, and draw batching across textures and render states, with scenes joined across `EndScene` and `BeginScene`.
- **Fewer waits on the graphics card**: software polygons that only store pixels no longer read the screen back, and Vulkan compares fog tables with a copy in memory instead of reading them from video memory at every draw.
- **Less work repeated every frame**: the Lock the game takes at the start of each frame only to learn the screen's address no longer makes the program fill and compare a whole-screen copy.
- **Texture preparation** in row bands on worker threads, with generated mipmaps.

What was measured, on the maintainer's PC during development (not a benchmark, and not a comparison with v0.1.6):

- Two Vulkan runs on Windows over the same levels (Beach and Industrial Jungle), before and after the fog-table change of this release: 43.2 FPS on average with 71.2% of frames under 60 FPS, then 228.2 FPS with 0.3% under 60 FPS; drawing the host's meshes went from 8.37 to 0.28 ms per frame. The slower run was a development build of this release, not v0.1.6.
- The measurements of each individual change, and the ones that were not measured in game, are recorded in [PERFORMANCE](PERFORMANCE.md).

No formal comparison of v0.1.6 and v0.1.7 under the same conditions has been made, so no overall speed-up is claimed. A log line at exit and every five minutes now summarises the session (`[performance] result:`): average and 1% low frame rate, share of frames under 60 FPS, and whether the processor, the graphics card or the frame-rate limit held it back. It stays in the log file; nothing is sent.

## GPU Rendering Improvements

- **Static and movable meshes drawn by the host.** Once the game has lit a mesh, the host keeps it in GPU buffers in its own space and draws every visible copy of it with one instanced draw per texture, sending only positions and the game's lighting each frame. Movable objects are lit again through the game's light list whenever they move or turn, and meshes that turn to face the camera are lit every frame. Textures are drawn from the finest level the card holds, so a mesh looks the same whichever of the game or the host draws it.
- **Correct order with software polygons.** A mesh with software-rasterised polygons wholly behind it is drawn right after them, where the game's depth sort places them. The game keeps drawing a mesh only when such a polygon reaches into the depth of one of the mesh's own visible polygons.
- **Software polygons on the GPU** (1.0.116): perspective-textured, bump-mapped and Gouraud-lit polygons the game still rasterises itself are drawn by the graphics card from the game's own texels, colour tables and lighting steps.
- **Depth for software polygons.** Polygons drawn by the game's software path are tested against the 3D scene's depth, so an object it draws (some vehicles and dinosaurs) no longer shows through trees or hills in front of it.
- **Near walls.** Walls, pipes and ground within a few centimetres of the camera no longer let what is behind them show through: the depth limit the game applies to each corner of a polygon is applied to each pixel.
- **Transparent polygons** (leaves, fences and other colour-keyed textures) are drawn before the game's depth sort with the depth buffer ordering them.
- **Alt+Tab keeps the screen.** The game used to release its screen and rebuild its whole Direct3D state when the window lost focus; the port now keeps them, so switching back is immediate and textures are not uploaded again.

## Stable Terrain and Pop-in Improvements

- **The level's full-detail terrain on the GPU.** The game's terrain was a set of adaptive polygons recomputed as the camera moved, which made the ground change shape and texture while you walked. With Direct3D 11 and Vulkan the full-detail terrain mesh of the level is drawn from persistent GPU buffers, with the original ground textures placed in world space, and the game's adaptive polygons are no longer drawn where the mesh covers the ground. Where the mesh cannot be drawn for a frame, the game's own terrain is drawn instead, so the ground is never missing.
- **Persistent for the whole frame.** The terrain stays in place for the whole frame, so terrain pages the game redraws later in the frame no longer flicker, and dinosaurs and objects behind a hill stay hidden.
- **Dark stripes and grid lines fixed.** Thin dark stripes along sharp terrain creases (from ambient occlusion on the full-detail mesh) and thin grid lines on the ground seen from above (texture filtering across tile edges) are gone.
- **Less work for the ground.** While the mesh draws the ground, the game prepares only the terrain its moving shadows touch.
- **World Detail Standard** keeps objects 3D as far as High and with the same models where the graphics card draws the meshes, and draws them 1.5x as far as their level's culling. An object drawn in the last frame stays drawn a little farther, so it does not blink at its culling distance.

This removes the terrain pop-in that was reported and reproduced during development, and the maintainer approved the result in play on Direct3D 11 and Vulkan on Windows. It does not claim that every kind of pop-in is gone in every level: objects still switch to impostors at a distance, and the Software renderer keeps the game's original terrain and distances. The full-detail mesh can cost the graphics card more than the adaptive terrain. A Vulkan card without clip distances keeps the game's terrain polygons and the earlier World Detail distances.

## Direct3D 11 and Vulkan

- **Vulkan catches up with Direct3D 11.** Every GPU operation the Direct3D 11 renderer offers the game now has a Vulkan counterpart, including the mesh store and the instanced mesh draws, the stable terrain and the fog in the vertex shader. The shared pixel tests compare both renderers with the game's own path; on Linux they need a real Vulkan driver and are skipped in the test environment.
- **Vulkan on Windows ends its session cleanly.** A Vulkan session could fault while Windows unloaded its libraries after the game had closed; after everything is saved and the log is closed, the program now ends without running that unload code.
- Direct3D 11 stays the default on Windows; Vulkan is the GPU renderer on Linux. The Software renderer is still offered on both and keeps the original look, without the GPU features above.

## Graphics Quality

- **No blue or cyan fringes on foliage.** Texels keyed out of leaves and plants kept their key colour (blue in the Industrial Jungle's palettes, the impostor cache's cyan background), and texture filtering showed it along leaf edges. Each keyed-out texel now takes the colour of the opaque texels around it, on every mip level, with all three renderers.
- **Fog in the vertex shader** matches the game's own fog tables; only the fog alpha may differ from the original, by one step of 255.
- Ambient occlusion no longer darkens the ground along terrain creases. The trade-off is that the ground under objects gets no contact shadow from ambient occlusion.

## Custom Levels and CE/ATX Compatibility

- **Loading crashes fixed (JPT-QDXC43).** A package whose `loader.ddf` leaves out a progress bar no longer stops the load: the port supplies, in memory and invisible, the controls the engine reports progress to. A package's own `loader.ddf` takes precedence over the campaign's translated copy.
- **Package menus drawn by the game.** A package's DDF menus use the game's own drawing and hit testing with their own layout, labels and controls, so buttons respond where they are drawn. Numeric labels look up the package's `menu/game_strings.txt` first.
- **Loading screens** use the scene's `LoadingImage` or ATX artwork first, then the layout's `BACKGROUND`, then the package's own loading image, and fill the game's view in fullscreen and windowed modes with their proportions kept. A package can also supply `menu/li_other_0.tga` for its own scenes.
- **Objective navigation.** Location triggers use their authored position, a collision trigger can use its fixed participant (such as a keycard reader), objectives outside the circular minimap's range show as an arrow on its edge, and a package map shown by Show Objective marks objectives outside the picture on its border.
- **ActJump and ActDie.** The port detects `ActJump = true` and `ActDie = true` on animals in a package's own worlds and enables those activities for its session: a jumping animal rates the jump from its physics velocity and the obstacle, and a dying animal can vocalise during the normal death sequence. An explicit `[Game] EnableAiActivityEx` in the package's `trespasser.ini` takes precedence (bit 13 ActDie, bit 15 ActJump, `0` turns both off).
- **Extended AI activities.** `EnableAiActivityEx` now covers the other twelve activities Trespasser CE acts on: ShoulderCharge (6), VocalOuch (8), VocalHelp (9), VocalHowl (10), MoveCommandAway (16), MoveCommandDontTouch (17), MoveCommandStalk (19), MoveCommandCircle (20), Dash (28), LookAt (30), Taste (31) and BackAway (35), each by its own bit of the 64-bit value. They are off unless the package asks for them. BackAway takes part in the brain's choice but moves nothing, as in Trespasser CE. They are covered by headless tests and have not been validated in play yet.
- **Wood and sap particles.** `EnableWoodSapParticles` in a package's `trespasser.ini` (`1` wood, `2` sap, `3` both) adds Trespasser CE's impact particles for the Wood and Sap materials to the game's own particle table after each level load; `0` and the campaign keep the original table.
- **Unresolved script references.** A `Script` or `ScriptAT` that names a class no script of the package declares no longer leaves the whole level without its scripts: as in Trespasser CE, that object goes without the script, the log names it (`SCRIPT_UNRESOLVED`) and the launcher shows no warning and keeps the level's state. A reference that a script the port cannot read may answer is still Limited Compatibility. Packages already installed are judged again when the launcher lists them, without importing them again.
- The compatibility states are unchanged: **Ready**, **Limited Compatibility**, **Invalid / Unsafe** and **Not Supported**. Ready is a scanner result, not a play-through, and no claim is made that every community level plays.

### Content Author Requests

At the request of their authors, some custom levels are not supported. They are marked Not Supported in the launcher and are not listed by Level Select. See [Content Author Requests](CUSTOM_LEVELS.md#content-author-requests).

## Fixes to the Original Game

These defects come from the 1998 engine itself, not from the port, and this release corrects them. The game files are not changed.

- **Thin lines around leaves.** Palms and other plants could show dark, broken lines along the edges of the flat planes their leaves are drawn on, far from the leaves themselves. When one polygon repeats a texture, the engine repeats it on every polygon that uses it, so texture filtering brought in the opposite side of the picture at each edge. The retail levels have the condition on several palms and on the umbrella willow. Transparent textures are now repeated only on the polygons that need it, with Direct3D 11 and Vulkan; the maintainer confirmed the lines are gone in play with Direct3D 11. The Software renderer, and the few frames in which the game draws a plant itself, keep the original rule.
- **Ground that changes shape and texture as you walk.** The engine rebuilt an adaptive terrain around the camera; the full-detail terrain is now drawn instead ([Stable Terrain and Pop-in Improvements](#stable-terrain-and-pop-in-improvements)).
- **Objects showing through trees and hills.** The engine ordered its software-drawn polygons by sorting alone; they are now tested against the depth of the scene.
- **Seeing through walls at close range.** The engine limits depth at the corners of a polygon, which let what is behind a wall right in front of the camera show through; the limit is now applied to each pixel.
- **A pixel written before the screen buffer.** The engine's bump-mapped rasteriser could store its first pixel at x = -1, which crashed at some resolutions ([Stability and Crash Fixes](#stability-and-crash-fixes)).

## Original Game Features

- **The cheat console (Ctrl+F11)** opens with either Ctrl key, and the game reads the modifier from the F11 press even if Ctrl was already released.
- **The level selection (Ctrl+Shift+Q, then W)**: holding Ctrl no longer lets W move the menu focus.

## Controls and Launcher

- **Cheats in the launcher.** The Cheats page sets what every session starts with: Movement Speed, Jump Height, Invulnerability, Infinite Ammo, Freeze Dinosaurs, Super Health, Noclip, Stealth Mode and Fly / Free Camera, all Off (or 1x) by default. F10 shows and changes them in a level; Heal, Teleport and Level Select stay in F10. Noclip and Fly / Free Camera go back to the saved value in another level or the main menu.
- **Window size** is offered at 720, 900, 1080, 1440 and 2160 lines for the chosen aspect ratio. An earlier launcher's `auto` reads as 1920x1080.
- **Performance optimizations are always on** and have no setting; a `performance_optimizations` line saved by an earlier launcher has no effect, and other settings are kept.
- **Right stick**: on the 64-bit host the pad's camera and cursor movement is no longer clamped to the window's pixels.
- **Menu clicks** use the pointer position at the moment of the click.

## Stability and Crash Fixes

- **Rasteriser crash** ([#9](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/9), [#10](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/10)). Both reports show a write one 16-bit pixel before the screen buffer, from the bump-mapped scanline routine of the game's self-modifying rasteriser, at 3416x1440. When the left edge of a polygon on the top row rounds to just below x = 0, that routine stores its first pixel at x = -1; on the original hardware that landed in neighbouring video memory. Every drawable surface now has 4 KB of its own memory before its first row and after its last, on the 32-bit and 64-bit hosts and with every renderer, so the store lands in the surface's margin and the picture is unchanged. Tests reproduce the store with the game's own routine and check the margins at 1920x1080, 2560x1440 and 3416x1440. The fix has not been confirmed on the reporters' machines yet.
- **Mouse buttons and the hand on Linux** ([#11](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/11)). In v0.1.6 for Linux the mouse buttons reached the menus but not the state the game reads to move the hand, so left click did nothing in a level. That state now follows the left, right and middle buttons, and a click shorter than one frame is no longer lost. The session log now records the first left click of each stretch of gameplay and whether the game read it. The fix has not been confirmed by its reporter yet.
- **Custom level loading** (JPT-QDXC43), as above.
- **Vulkan exit on Windows**, as above.
- **Crash after 264 seconds** ([#7](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/7), v0.1.4, inside `IDirectDrawSurface::Flip`) is not claimed fixed: the fault was in a Windows or driver library and no change of this release is known to address it. It stays open until it is confirmed with v0.1.7.

## Windows and Linux

| | Windows x64 | Linux x86_64 (AppImage) | Steam Deck |
|---|---|---|---|
| Program | native 64-bit, the primary platform | native 64-bit, experimental | the Linux AppImage, experimental |
| Renderers | Direct3D 11 (default), Vulkan, Software | Vulkan, Software | Vulkan, Software |
| GPU meshes and stable terrain | Direct3D 11 and Vulkan, played | Vulkan, headless tests only | not tested |
| Played for this release | yes, by the maintainer | no | no |

The Linux build is made on Ubuntu 20.04 and needs glibc 2.31 or newer; the binary's real glibc requirement is checked when the AppImage is built. Linux keeps the same `game`, `user_data` and `logs` folders next to the AppImage.

## Updating from Earlier Versions

**From v0.1.6 or earlier (32-bit).** The launcher offers v0.1.7 as usual. The release carries the 64-bit ZIP twice: as `JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip`, and byte for byte under `...-windows-x86.zip`, the only name the 32-bit updater looks for. Installing it:

- replaces `trespasser_recomp.exe`, `trg-updater.exe` and the Visual C++ runtime DLLs with their 64-bit versions (the two 32-bit runtime DLLs of v0.1.6 have the same names and are replaced), and adds the two new runtime DLLs and the program's assets;
- keeps `game` (every installed game version), `user_data` (settings, saves, cheats, custom levels and caches) and `logs`, which are not in the package;
- backs up each replaced file and restores the 32-bit installation if a replacement or the restart fails.

This path was tested with synthetic installations through the same download, staging and install steps as the published v0.1.6 updater, not with that updater itself on a real installation. If an update is cut off while files are being replaced (power loss, the helper ended), 32-bit and 64-bit files can be left mixed and the program may not start: extract the ZIP and copy its files over your installation folder.

**By hand:**

1. Download `JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip` and close the launcher and the game.
2. Extract it. It holds one folder with `trespasser_recomp.exe`, `trg-updater.exe`, `vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll`, `msvcp140_2.dll`, `assets`, `licenses` and `README.txt`.
3. Copy those files over the same files of your installation folder, the one that holds `game`, `user_data` and `logs`.

A 32-bit Windows cannot run this release. From v0.1.7 on, the installed launcher looks only for `windows-x64` and installs only a 64-bit program.

On Linux, replace the AppImage file with the new one; `game`, `user_data` and `logs` next to it are kept.

## Security and Release Quality

- **64-bit protections.** The program is built with high-entropy ASLR, dynamic base and DEP (`NX_COMPAT`); no packer, obfuscation or code encryption. The release checks refuse a 32-bit program or DLL, a program without these flags, a PE that names a PDB, debug sections, unlisted programs or DLLs, game or player files, and files that contain a development path (in ASCII and UTF-16).
- **No registry writes.** The game's registry settings are kept in `user_data\saves\recomp-registry.txt`; keys outside the game's are only read, and creating or writing one is refused.
- **Updater.** Unchanged in its checks (HTTPS to GitHub only, published size and SHA-256, safe ZIP entries, backup and rollback); the 64-bit launcher additionally refuses a package whose program is not 64-bit.
- **Kaspersky report on v0.1.6** (comment on [#10](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/10)): it names no detection, so its cause is not known and it is not declared a false positive. The findings from the sources are in [RELEASE_SECURITY](RELEASE_SECURITY.md#kaspersky-report-on-v016-issue-10).
- **Final verification** of the v0.1.7 files: see [Security](#security).

## Known Limitations

- **Linux and Steam Deck**: the 64-bit host, GPU meshes and stable terrain are covered by headless tests on Linux, but v0.1.7 has not been played on Linux or on a Steam Deck. Vulkan GPU tests cannot run in the Linux test environment (no driver); they are reported as skipped, not passed.
- **Not confirmed in play** on the 64-bit Windows program: HD video playback, and the 1.0.116 software polygons drawn on the GPU on their own. A play-through of each of the four game versions and of the Software renderer is not recorded.
- **Pop-in**: the terrain pop-in is gone where the graphics card draws the terrain; objects still turn into impostors at a distance, and the Software renderer keeps the game's original behaviour.
- **Ambient occlusion** does not darken the ground under objects.
- **Upgrade from v0.1.6** was tested on synthetic installations only; see [Updating from Earlier Versions](#updating-from-earlier-versions).
- **Windows 10 before version 1903** is no longer supported.
- **Issue #7** remains open; **issues #9, #10 and #11** are fixed in the code and covered by tests but not yet confirmed by their reporters.
- **Custom levels:** Ready is a scanner result, not a play-through; Limited Compatibility levels play without what the port lacks; some levels are not supported at their authors' request.
- The Windows executable and updater are unsigned.
- All other limitations in the [v0.1.6 notes](https://github.com/saulob/jurassic-park-trespasser-recomp/blob/main/docs/RELEASE_NOTES_v0.1.6.md#known-limitations) and earlier notes still apply, except those about the 32-bit Windows program.

## Testing

- **During development**: the maintainer played the 64-bit Windows program with Direct3D 11 and Vulkan (Beach, Industrial Jungle and other levels), with the gameplay logs recorded in [PERFORMANCE](PERFORMANCE.md).
- **Headless checks run in the final code review**: the updater suite (407 checks, 0 failures, including the upgrade from a 32-bit installation and its rollback), the release-check self-test of `tools\verify-release.ps1`, and the packaging and release-name tests (61 tests, 0 failures, 4 skipped on Windows because they need Linux tools).
- **To be completed with the final build**: the full Windows and Linux gate, the Direct3D 11 and Vulkan renderer suites, the release validators on the final ZIP and AppImage, and the glibc check of the AppImage. Their results will be added here.
- **Not tested here**: gameplay on Linux and the Steam Deck, audio devices, controllers on real hardware and custom-level play-throughs need manual testing; headless tests are not a substitute for it.

## Credits and Acknowledgements

Thanks to everyone who tested v0.1.6, reported problems and sent logs, including the reporters of [#9](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/9) and [#10](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/10), whose logs pinned the rasteriser crash to one pixel, and the reporter of JPT-QDXC43; to Nick3069 and the TresCom community; and to the original Trespasser CE and ATX developers whose work defines the behaviour followed here.

The full credits are in the [v0.1.0 notes](https://github.com/saulob/jurassic-park-trespasser-recomp/blob/main/docs/RELEASE_NOTES_v0.1.0.md#credits-and-acknowledgements).

## Downloads

| Platform | File | Checksum file |
|---|---|---|
| Windows 10 (1903+) / 11, 64-bit | [`JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip`](https://github.com/saulob/jurassic-park-trespasser-recomp/releases/download/v0.1.7/JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip) (size to be filled) | [`.zip.sha256`](https://github.com/saulob/jurassic-park-trespasser-recomp/releases/download/v0.1.7/JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip.sha256) |
| Linux x86_64 / Steam Deck (experimental) | [`JurassicParkTrespasserRecompiled-v0.1.7-x86_64.AppImage`](https://github.com/saulob/jurassic-park-trespasser-recomp/releases/download/v0.1.7/JurassicParkTrespasserRecompiled-v0.1.7-x86_64.AppImage) (size to be filled) | [`.AppImage.sha256`](https://github.com/saulob/jurassic-park-trespasser-recomp/releases/download/v0.1.7/JurassicParkTrespasserRecompiled-v0.1.7-x86_64.AppImage.sha256) |
| For the v0.1.6 updater only | [`JurassicParkTrespasserRecompiled-v0.1.7-windows-x86.zip`](https://github.com/saulob/jurassic-park-trespasser-recomp/releases/download/v0.1.7/JurassicParkTrespasserRecompiled-v0.1.7-windows-x86.zip): the same 64-bit ZIP as the first line | [`.zip.sha256`](https://github.com/saulob/jurassic-park-trespasser-recomp/releases/download/v0.1.7/JurassicParkTrespasserRecompiled-v0.1.7-windows-x86.zip.sha256) |

These links work once the release is published.

Debug symbols, development builds, game data, community levels, saves and logs are not published.

## Checksums

To be filled from the final package run. The `.sha256` files published with the release contain:

```
<to be filled>  JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip
<to be filled>  JurassicParkTrespasserRecompiled-v0.1.7-windows-x86.zip
<to be filled>  JurassicParkTrespasserRecompiled-v0.1.7-x86_64.AppImage
```

The two Windows ZIPs have the same SHA-256.

Inside the Windows ZIP:

| File | SHA-256 |
|---|---|
| `trespasser_recomp.exe` | to be filled |
| `trg-updater.exe` | to be filled |

## Security

To be filled after the maintainer checks the final files on VirusTotal. No result of an earlier release or build applies to them.

VirusTotal is an additional verification step, not an absolute guarantee of safety. Verify the SHA-256 values before running a file, and download only from this repository's Releases page.

| File | SHA-256 | VirusTotal |
|---|---|---|
| Windows ZIP: `JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip` (and its `windows-x86` copy) | to be filled | to be filled |
| Linux AppImage: `JurassicParkTrespasserRecompiled-v0.1.7-x86_64.AppImage` | to be filled | to be filled |
| Windows program: `trespasser_recomp.exe` (inside the ZIP) | to be filled | to be filled |
| Windows updater: `trg-updater.exe` (inside the ZIP) | to be filled | to be filled |

The project does not distribute commercial game files or community levels. You must supply your own legally obtained copy of the game.

## Full Changelog

[v0.1.6...v0.1.7](https://github.com/saulob/jurassic-park-trespasser-recomp/compare/v0.1.6...v0.1.7)
