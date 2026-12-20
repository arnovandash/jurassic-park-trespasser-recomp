<div align="center">

# Jurassic Park: Trespasser - PC Port

### Native recompilation of the original 1998 PC game, with modern Windows support, experimental native Linux and Steam Deck support, modern graphics and display options, community custom levels, a minimap, compass and waypoints, gameplay improvements and the TRG launcher

[![Latest release](https://img.shields.io/github/v/release/saulob/jurassic-park-trespasser-recomp?style=for-the-badge&label=release&color=d89a2b&labelColor=0b1a12&include_prereleases&cacheSeconds=300)](https://github.com/saulob/jurassic-park-trespasser-recomp/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/saulob/jurassic-park-trespasser-recomp/total?style=for-the-badge&color=d89a2b&labelColor=0b1a12&cacheSeconds=300)](https://github.com/saulob/jurassic-park-trespasser-recomp/releases)
![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20experimental%20%7C%20Steam%20Deck%20experimental-2f7a46?style=for-the-badge&labelColor=0b1a12)

<sub>The game's machine code is translated to C once, ahead of time, and compiled into a native program. <b>It is not an emulator</b>, and on Linux it uses <b>no Wine and no Proton</b>. <b>No commercial game files are included</b>: bring your own legally obtained Trespasser disc image.</sub>

</div>

<img width="958" height="762" alt="2026-11-23_16-05" src="https://github.com/user-attachments/assets/67eab2b7-17bc-4d5b-928f-694cabb9e9eb" />

*Jurassic Park: Trespasser* was released for Windows by DreamWorks Interactive in 1998. This project is a static recompilation of that retail game: its levels, physics, dinosaurs, weapons, audio and videos run as native code on a modern host, with a modern renderer, display modes, navigation aids, controls and a launcher around it. The game is playable and still in testing, not a final remaster.

## Status

**v0.1.7, the Native 64-bit and Graphics Update** (a native 64-bit Windows program, the game's meshes and terrain drawn by the graphics card with Direct3D 11 and Vulkan, a stable ground without terrain pop-in, fixes for the rasteriser crash of issues #9 and #10, custom-level menus and loading screens, CE dinosaur jump and death activities, and cheats in the launcher; see the [v0.1.7 release notes](docs/RELEASE_NOTES_v0.1.7.md)). It follows v0.1.6, the Original Features and Stability Update ([v0.1.6 release notes](docs/RELEASE_NOTES_v0.1.6.md)), and v0.1.5, the Compatibility and Performance Update ([v0.1.5 release notes](docs/RELEASE_NOTES_v0.1.5.md)). Windows is the primary platform; the native Linux x86_64 build (AppImage), which also targets the Steam Deck, is experimental. The game installs from your disc image or an existing installation, starts, and runs its menus and levels with the Direct3D 11, Vulkan or software renderer.

| Milestone | State |
|---|---|
| Disc and executable inventoried, target fingerprinted | done ([ANALYSIS](docs/ANALYSIS.md)) |
| All of `.text` lifted to C: 0 lift errors, 0 unimplemented instructions, 0 unresolvable constant targets | done |
| Native 64-bit host on Windows and Linux: 271 of the 297 imports answered by the host and the lifted MSVCIRT; the other 26 are never reached in headless runs and stop the game with a logged message ([X64_MIGRATION](docs/X64_MIGRATION.md)) | done (v0.1.7) |
| Host, launcher and installer build and run | done |
| Menus, video and audio | working |
| Levels and gameplay | playable, in testing |
| Linux and Steam Deck | experimental, not validated on a Steam Deck |

## Screenshots

<img width="1114" height="669" alt="2026-11-23_16-07" src="https://github.com/user-attachments/assets/fbb86b76-9199-4124-be0a-75f059b63d92" />

<img width="1114" height="672" alt="2026-11-23_16-09" src="https://github.com/user-attachments/assets/9d23f6db-d4e1-4a53-9641-09db13c4502f" />

<img width="1113" height="669" alt="2026-11-23_16-11" src="https://github.com/user-attachments/assets/a52d7816-c718-4d99-94b3-d93469b8575b" />


## Features

- **Native static recompilation**: the retail executable's code runs as C on the host CPU. No CPU emulator, no Wine, no Proton
- **Modern graphics**: Direct3D 11 on Windows, a Vulkan 1.2 renderer on Windows and Linux, and the original software renderer as a fallback, with render resolutions up to 4K
- **True Ultrawide**: 21:9 and 32:9 show more of the world at the sides instead of stretching the picture
- **Minimap, compass and waypoints**: a circular minimap, a compass strip, creature and vehicle markers, 3D objective markers and a distance readout, none of which existed in 1998
- **Gameplay improvements**: Quick Save and Quick Load, Dual Stow, Active AI, physics and collision fixes, and a reimplemented subset of the official 1.1 patch
- **Cheats panel** (F10) with movement speed, jump height, invulnerability, infinite ammo, frozen dinosaurs, health, noclip, stealth, teleport, Level Select and a free camera, beside the game's own cheat console (Ctrl+F11) and level selection (Ctrl+Shift+Q+W)
- **Modern controls**: keyboard, mouse and SDL3 gamepads (Xbox, PlayStation, Switch, Steam Deck) with hotplug, glyphs and rebindable buttons
- **Custom Levels**: community levels and fan missions imported from ZIP, 7z, RAR or a folder, checked level by level before they are installed, with support for many Trespasser CE and ATX features and their own saves
- **TRG launcher** that imports your disc image or existing installation, selects the installed version, saves its settings, updates the port, and sends privacy-filtered bug reports
- **Seven languages**, video subtitles, restored English dialogue and corrected caption timings
- **Portable**: saves, settings and logs stay next to the program
- **Experimental native Linux and Steam Deck** AppImage

## Custom Levels

The launcher's **Custom Levels** page plays community levels and fan missions, on Windows and Linux.

1. Open the launcher.
2. Select **Custom Levels** in the sidebar.
3. Choose **Import ZIP / 7z / RAR** or **Import Folder** and select the level package, or **Link External Folder** to play a folder where it is.
4. Check the status of each level: **Ready** (green), **Limited Compatibility** (yellow) or **Invalid / Unsafe** (red), and open **Compatibility details** for the reasons.
5. Press **Play** on a Ready level, or **Play Anyway** on a Limited Compatibility level and confirm the warning. The game opens on the main menu of that package, as with a Trespasser CE mod: **New Game** starts what the package's `fm.ini` names (`StartLevel`, as in Trespasser CE; the level you chose for a package without an `fm.ini`), **Load** lists the package's own saves, and the game's Level Select (Ctrl+Shift+Q+W) lists the scenes of the package and of the game.

- **Checked before installing.** Every level of a package is judged on its own: missing files, damaged or unsupported archives, unsupported features and readme instructions are reported per level. A package installs when at least one of its levels is Ready or Limited Compatibility; a package with only Invalid / Unsafe levels, or with an unsafe file, is refused.
- **Ready** means that the automated compatibility scanner found no known blocking issues. It does not guarantee full gameplay compatibility: most Ready levels have not been played from start to finish in the port.
- **Limited Compatibility** means the level uses something the port does not have yet, such as a Trespasser CE script function or an ATX option, and the game can leave it out. **Play Anyway** shows a **Compatibility Warning** with the reasons; **Cancel** is the default, and the answer counts for that start only. Expect graphical issues, broken scripts, gameplay problems or crashes.
- **Invalid / Unsafe** levels (missing or damaged files, formats or limits the engine cannot take, unsafe paths) are never started, by the launcher or by the game.
- **Compatibility report**: a level that is not Ready has **Bug Report**, which puts its compatibility reasons in a report you can preview and choose to send; after a problem in a level, Bug Report picks the log of its last run. Nothing is sent automatically.
- **Levels you already have**: you do not need a ZIP. **Import Folder** installs a copy of an extracted level's files in `user_data\custom_levels`; your folder is not changed. **Link External Folder** plays one or several levels where they already are, without a copy: the folder is only read, it must stay where it is, and **Unlink** forgets it without deleting anything in it. A moved folder shows **Folder unavailable** and can be found again with **Relocate Folder**; its saves stay.
- **Trespasser CE mod folders**: link a folder with `tp_mod.ini` and each fan mission of its `FMPath` becomes a package, with the shared folders `ModPaths` and `UberModPaths` name and nothing reorganised, copied or packed. Not every mod is supported: each mission goes through the same checks.
- **Custom menus and loading screens**: each package dialog keeps its authored layout and the game's hit testing. Compatible dialogs scale proportionally in the HD frontend, with guest rendering for unsupported layouts. Loading artwork fills the game viewport with a centered, proportional crop. The package's layout keeps its captions and visible progress bars, and missing controls are supplied invisibly for the engine.
- **Trespasser CE and ATX**: extended ActionTypes, ATX's particle rain, textures (BMP, TGA, DDS DXT1-DXT5 with mipmaps and alpha), normal maps, custom skies (including the `2X_ALPHA` and `2X_BURN` blend modes), scene formats 23-26 and larger engine limits for custom sessions.
- **Scripts**: the port embeds the Squirrel interpreter and implements part of Trespasser CE's scripting API, so a level's scripts can call into the game. Each level gets its own script machine with memory and instruction budgets.
- **Isolated from the campaign**: levels are installed in `user_data\custom_levels`, saves go to their own folder per package, and nothing in the installed game is changed. No program inside a package is ever run.
- **Readme**, **Open Folder** and **Delete** for each imported package (**Rescan** and **Unlink** for a linked one); **Restart** reloads the level completely; a generated minimap and objectives appear when the level has the information for them.
- **Bug Report** includes the selected level's analysis and compatibility.

- **Script keys**: a level whose Trespasser CE scripts read the USER commands gets keys for them (`script_user1_key` to `script_user8_key` in `trespasser.ini`; the keys 1 to 8 by default).
- **Extended dinosaur AI**: custom levels enable ActJump and ActDie from their animal properties. An explicit package `EnableAiActivityEx` takes precedence and also turns on Trespasser CE's other twelve activities (shoulder charge, vocals, stalking, circling, dash and more), which still await validation in play.
- **Wood and sap particles**: a package's `EnableWoodSapParticles` (`1` wood, `2` sap, `3` both, in its `trespasser.ini`) adds Trespasser CE's impact particles for those two materials.
- On Linux and the Steam Deck, the launcher's own file browser chooses the package when `zenity` or `kdialog` is not available.

See the [Custom Levels guide](docs/CUSTOM_LEVELS.md), [CE scripting reference](docs/CE_SCRIPTS.md) and [CE and ATX ActionTypes 99–121](docs/CE_ATX_ACTIONS.md). Some packages are marked Not Supported: see [Content Author Requests](docs/CUSTOM_LEVELS.md#content-author-requests).

**Custom level limitations**

- Not every community level is supported, and most Ready levels have not been played from start to finish in the port. No scripted community level has been confirmed in a full play-through yet.
- Not implemented: `MaxAiActivateOnRenderDist`, texhw textures on meshes the original game bump-maps, stars and meteors sky layers and the rest of CE's scripting API the port does not have yet. Scripted actions (ActionType 99), with `GetDuration` and `GetGroffObjTransform`, and instance scripts reading their object's properties are implemented and still await validation in play. `EndGameDDF`, `OnGameCompleted`, `OnLevelTransitionRequested`, `SignalGameCompleted` and `OnLevelEnd(false)` are supported. A level that needs a missing feature is listed as Limited Compatibility, with the reason, and plays without it only through Play Anyway. The full list is in the [v0.1.5 release notes](docs/RELEASE_NOTES_v0.1.5.md#known-limitations).
- A linked folder on Windows must have a path the system's code page can spell and its files at most 250 characters deep; otherwise use **Import Folder**.
- Encrypted, multi-volume and RAR 1.5 archives, and RAR dictionaries over 256 MB, are refused: extract them and use **Import Folder**.
- Scripts run with memory and instruction budgets and without file, system or thread access; that limits what a script can reach, but it is not a guarantee that a faulty script cannot slow down or stop the game.

## Graphics

- **Renderers**: Direct3D 11 is the Windows default; Vulkan 1.2 is a native backend on Windows and Linux (the Linux default); Software is the game's own renderer and the fallback. The renderer is chosen at start and stays for the run. On Windows, D3D11 is the recommended path.
- **Native resolution**: 720p, 1080p, 1440p, 4K, Native and custom sizes; the 3D world, text and viewport use the render size, which does not depend on the window size. Menus and videos keep their 4:3 canvas, centred and scaled.
- **Field of view**: 60 to 110 degrees across the 4:3 view (75, the original, by default).
- **Texture filtering and anti-aliasing**: anisotropic filtering up to 16x, MSAA up to 8x where the card supports it, and generated mipmaps (the game's files are never changed). **Nearest (Unfiltered)** keeps the 3D world's textures sharp and pixelated while every other graphics improvement stays on.
- **World detail** (Standard, High, Maximum): how far objects are drawn and stay real 3D models, which sets how much pop-in you see. With Direct3D 11 or Vulkan, Standard draws objects 1.5 times as far as the level's culling, keeps them 3D out to 50-300 m before they become flat impostors (15 m in 1998) and keeps every mesh at its most detailed level, as CE's `ForceMaxObjectDetail`, so no object switches to a lower model. High draws 2.0 times as far with finer terrain; Maximum draws 3.0 times as far and keeps objects 3D the longest. On a Vulkan card without clip distances, where the processor still prepares the game's meshes, Standard draws 1.2 times as far, keeps objects 3D out to 25-150 m and uses the game's own levels of detail. Textures and impostors use 256 pixels instead of the 1998 limit of 128. Details in [LAUNCHER](docs/LAUNCHER.md).
- **[Stable terrain](docs/PERFORMANCE.md#stable-terrain)** is on by default with Direct3D 11 or Vulkan. After the game draws the first terrain frame, the renderer tries to draw the level's full-detail terrain mesh. It samples the original ground textures in world space, including when the game splits and redraws terrain to hide objects behind it or draws one of its terrain pages again. Transparent texels reveal the layers below them in height order, with each layer's coverage fixed at the original texels while its colours are filtered. The renderer keeps the initial light and updates moving shadows separately. If the mesh cannot be drawn, the game's adaptive polygons retain the world-space materials when available. Set `JPT_STABLE_TERRAIN=0` to compare with the original terrain.
- **Continuous 3D** is an experimental [development mode](docs/PERFORMANCE.md#continuous-3d) for Direct3D 11 and Vulkan. It keeps children in range independently of their parent's mesh, checks opaque coverage before using occlusion proxies and preserves small foliage cutouts. It is off by default, including in development runs. Visual quality and performance still need in-game validation. The launcher and packaged defaults are unchanged.
- **Performance optimizations** (Direct3D 11 and Vulkan): a render thread, persistent shader and pipeline caches, shader compilation on worker threads and Vulkan bindless textures, always on where the graphics card and driver support them. The picture is the same. **Frame rate limit** and **VSync** are separate settings; see [PERFORMANCE](docs/PERFORMANCE.md).
- **Ambient occlusion** (Off to Ultra), **water refraction** and **enhanced sky**, as Direct3D 11 and Vulkan passes. Ambient occlusion respects the fog.
- **Fog and Shadows**: the original distance fog and the shadows of objects and dinosaurs can each be turned off, in every renderer; terrain shadows keep their contrast at the default brightness, and Gamma 8 and 9 no longer remove them.
- **Texture cache and streaming**: texture memory grows from 24 MB to 96 MB, and uploads are timed precisely so new scenery gets its textures sooner.
- **HD front end, loading screens and videos**: rebuilt at the screen's resolution from the game's own art. **No HD texture pack is included**; the 3D world uses the original textures.
- **Window and presentation**: Windowed (1920x1080 by default, sizes by aspect ratio) and Borderless Fullscreen (F11), monitor selection, Letterbox or Stretch, VSync on or off, FPS in the title and a frame counter (F6).

The Linux build shares these with Windows through Vulkan (render resolution, aspect ratio, filtering, MSAA, ambient occlusion, water, sky, HD front end and videos), checked by headless tests only. See [Linux and Steam Deck](#linux-and-steam-deck-experimental).

What changed under the hood (64-bit host, renderers, graphics and the 3D work in progress) is summarised in [TECHNICAL_IMPROVEMENTS](docs/TECHNICAL_IMPROVEMENTS.md).

## Ultrawide

- **Widescreen (Hor+)**: 16:9, 16:10, 21:9 and 32:9 keep the vertical view of the original 4:3 camera and add world to the left and right, with no stretching and no holes at the edges.
- **True Ultrawide** is this Hor+ rendering at 21:9 and 32:9: a 21:9 screen shows more than 16:9, and 32:9 more than 21:9. It is supported on **Windows**.
- **Stretch is not ultrawide.** The launcher's Presentation setting has Letterbox (keeps the picture's shape, with bars) and Stretch (fills the window by stretching the finished picture). Stretch does not add any world to the sides; use Letterbox for correct geometry.
- Menus and dialogs stay 4:3 and are pillarboxed. There is no dedicated ultrawide HUD layout.
- On **Linux**, the 64-bit host shared with Windows plays at the Aspect Ratio setting's shape with the same Hor+ camera; this has been checked by headless tests only, not on Linux hardware.

## Navigation

The minimap, compass, objective markers and waypoint were added by this port; the 1998 interface had none of them.

- **Minimap**: circular, bottom-left, player-up, fixed 2x zoom. Press **F5** (keyboard) or **L3 + R3** (gamepad) to toggle it. It can start on or off from the launcher's Gameplay page (**Enable Minimap**, On by default).
- **Terrain appearance**. The minimap reads the level's own terrain colours (its GRF, PID and SWP or SPZ files) and composites the visible terrain layers over the base picture, before 3D lighting. It builds the raster once the level is ready, caches it in `user_data\cache\minimap`, and uses the geometric land colour where the terrain data is unavailable. Water and landmarks come from the level's guide; ocean floors and invisible swim limits are never drawn as landmarks.
- **Compass** and **Waypoints**: the compass strip with the cardinal directions, and the objective markers (3D diamond and arrow, distance, route markers, and the objective on the compass and the minimap). Each has its own On/Off switch in the launcher's Gameplay page (**Enable Compass**, **Enable Waypoints**, both On by default), independent of each other and of the minimap; they have no hotkey.
- **Creature markers**: red when the animal's brain is awake and engaged, green otherwise; the dot grows in four steps with the animal's size.
- **Vehicle markers**: ground vehicles such as jeeps, trucks and the Unimog appear as small orange rectangles.
- **Compass**: a strip at the top of the picture. The objective is a diamond with Anne's distance in metres, and an arrow when it is beyond the ends of the strip.
- **Waypoints and 3D markers**: the waypoint is **the current objective**, not a point you place. A diamond marks it in the 3D picture and becomes an edge arrow when it is off-screen. Where a level has stepping stones on the route, chevrons mark the next ones. A custom level has objectives and a waypoint only because they are generated from its own triggers (each hint the level sets leads to the triggers that set the next one, the last to its exits); a level with no hint has its exit as the one objective, and a level whose world is not the installed game's own may have no map or objective information. Arbitrary objects of a level are not waypoints.
- **Objectives**: **F3** (or D-pad Right) lists them; **F4** (or D-pad Down) shows the current title under its distance for 4 seconds. Objectives follow the game's own hints in the eight campaign levels.
- Everything hides in menus, dialogs, videos and loading screens.

## Gameplay

- **Quick Save and Quick Load**: **F7** saves the level in progress to its own slot (a normal retail save, listed as "Quick Save"); **F8** loads it. Both keys are rebindable.
- **Level Select** (F10 Cheats), numbered in the game's order.
- **Dual Stow**, **Active AI** (6 creatures active instead of 3), **water refraction**, **enhanced sky**, **maximum object detail**, mouse sensitivity and restored footstep and collision sounds, from [Trespasser CE-inspired improvements](#trespasser-ce-inspired-improvements).
- **Physics, collision and stability fixes**: a subset of the official v1.1 build 117 patch, widescreen culling, clean shutdown and window presentation fixes ([Official Trespasser v1.1 build 117 fixes](#official-trespasser-v11-build-117-fixes)).
- **Gameplay options** in the launcher: Skip Intro, Video subtitles, Minimap, Compass, Waypoints, Dual stow, Active AI, Official Patch 1.1. Every option has an Original or Off choice that keeps the retail behaviour.

## Cheats

Press **F10** in a level or from the main menu.

| Cheat | Scope |
|---|---|
| Movement Speed (0.5x to 10x), Jump Height (0.5x to 5x), Invulnerability, Infinite Ammo, Freeze Dinosaurs, Super Health, Noclip, Stealth Mode, Fly / Free Camera | Saved in the launcher's Cheats page as the starting value (Off by default); F10 changes them for the running session only |
| Health (fill), Teleport, Level Select | Actions in F10 |

Free Camera and Noclip go back to the launcher's value in another level or the main menu, and a save never keeps a cheat.

The game's own cheat console (**Ctrl+F11** in a level) and original level selection (**Ctrl+Shift+Q+W** in the main menu) are separate from F10 and run the retail code ([Controls](docs/CONTROLS.md)); they are restored from the game's own code. Ctrl+F12 does nothing in a player build.

## Controls

- **Keyboard and mouse**: the game's own bindings are the defaults and are remapped in the game's Options > Controls screen. Menu clicks use the pointer position at the time of the click. Mouse sensitivity (0.25 to 4.00) and the port's hotkeys are in the launcher.
- **Gamepads** (SDL3): Xbox, PlayStation, Switch and Steam Deck controllers, together with the keyboard and mouse, with hotplug.
  Right-stick look uses the game's internal coordinates at any window size. Release the stick after closing a menu or overlay to resume looking.
- **Analog movement**, a layout built around Anne's arm, menu navigation, rebindable buttons, stick and trigger deadzones, look sensitivity and Y inversion.
- **Button glyphs** follow the device used last (Xbox, PlayStation, Steam Deck, Nintendo or generic); the tutorial prompts show the bound key or button.
- **Ctrl+F11** opens the game's own cheat console in a level with either Ctrl key. **Ctrl+Shift+Q, then W** opens its level selection in the main menu. Holding Ctrl keeps W from moving menu focus. See [Cheats](#cheats).
- **F2** (or View) shows a controls card in a level. Rumble is not driven by any game event, so there is no vibration.

Details: [CONTROLS](docs/CONTROLS.md).

## Launcher

The TRG launcher opens before the game and keeps its settings in `user_data/launcher/trespasser.ini`.

| Page | What it does |
|---|---|
| Play | Game status, version selection, Import and Reinstall, Remove version |
| Display | Display mode, window size, monitor, aspect ratio, presentation |
| Graphics | Renderer, graphics card, render resolution, field of view, anti-aliasing, ambient occlusion, water, sky, texture filtering, VSync |
| Gameplay | Language, Minimap, Compass, Waypoints, Video subtitles, Skip Intro, Dual stow, Active AI, Official Patch 1.1 |
| Controls | Gamepad bindings and feel, mouse, hotkeys |
| Cheats | Starting values of the persistent cheats |
| Bug Report | A description and one privacy-filtered log, with a preview |
| About | Credits, folders, settings file, reset, versions |

It also imports a disc image (ISO), checks for updates ([Updates](docs/LAUNCHER.md#updates)), and keeps `game`, `user_data` and `logs` next to the program. See [LAUNCHER](docs/LAUNCHER.md) and [user data](docs/user-data.md).

## Gameplay details

### Trespasser CE-inspired improvements

Selected improvements were reimplemented natively in this port after studying Trespasser CE. The port does not include
Trespasser CE, does not need it, and does not read its executable, DLLs or `tp_mod.ini`: everything below is the port's
own code over the retail game (the graphics ones are Direct3D 11 and Vulkan passes; no DirectX 9 code). Every option has an Off
or Original choice that keeps the retail behaviour.

- **Quick Save / Quick Load**, always available: F7 saves the level in progress to its own slot (`SAVEGAME.QCK`, a
  normal retail save, listed as "Quick Save" in the Load screen), F8 loads it, in a level or from the main menu. Both
  keys can be changed in the launcher's Controls page.
- **Dual stow** (Gameplay > Trespasser CE): one item on the belt and one on the back with the hand free. Saves stay
  retail saves.
- **Active AI** (Gameplay > Trespasser CE): Enhanced lets 6 creatures be active at once instead of the retail 3, as
  CE's `MaxActiveAi`; Original keeps the retail limit. Saves stay retail saves.
- **Water refraction** (Graphics): the scene behind water is distorted by the game's own wave heights, after CE's
  refractive water, as a Direct3D 11 or Vulkan pass (a GPU copy or MSAA resolve of the scene and one shader; no CPU readback).
- **Enhanced sky** (Graphics): the sky fades into the level's fog colour towards the horizon by view direction with the
  level's own sky fog band, as CE's enhanced sky, in Direct3D 11 or Vulkan over the retail sky plane and texture.
- **World detail Maximum** (Graphics): every object keeps its most detailed model, as CE's `ForceMaxObjectDetail`.
- **Mouse sensitivity** (launcher, Controls > Keyboard & Mouse): one value for both axes, as CE's
  `MouseSensX`/`MouseSensY`.
- **Footstep and collision sounds** no longer go silent after loading a save or restarting a level (always on).

Credits: [Trespasser CE](https://www.trescomforum.org/viewtopic.php?t=10674) by Lee Arbuco;
[CE Patcher Large Version](https://www.trescom.org/download/ce-patcher-large-version/) by yochenhsieh, hosted by
TresCom; [Trespasser Mod Manager](https://github.com/miketheraptor/Trespasser-Mod-Manager) by MikeTheRaptor, used as a
reference for CE's configuration options.

### Official Trespasser v1.1 build 117 fixes

DreamWorks Interactive released an official v1.1 (build 117) patch in November 1998. The port runs the retail 1.0
build 116 and reimplements selected fixes from that patch natively, studied by comparing the two builds and their
level files. The patch does not need to be installed, and none of its files are included or read.

- **Patch 1.1 fixes** (Gameplay > Official Patch 1.1, On by default): the levels' terrain mesh tolerances
  (`TrrPixelTol` 8 to 10, `TrrPixelTolFar` 20 to 50, the patch's "Adjusted terrain texture resolution") are applied to
  the retail level scenes as they load, only when each file is the retail one. Off keeps the retail values. Saved games
  are not changed and stay retail saves.
- **Occasional object disappearance** (same setting): when an object moves, build 117 no longer lets the world place
  it inside a more detailed partition that the renderer skips at lower render qualities (`CPartition::bAddChild`).
- **Jump consistency**: a jump request stays pending until it fires or 25 physics steps fail to find ground, and a
  held jump key keeps asking, so a press between physics steps is no longer lost.
- **Object pickup, keypad interaction, centering aim**: build 117's hand: an empty hand rises toward the view and is
  tucked at the shoulder while something blocks the way, reaches 0.7 m instead of 0.8 m, can grab only once settled,
  holds a picked-up object 2 s instead of 1 s before pulling it in, and the view no longer chases a settling hand or
  recentres a held gun.
- **Interpenetration of compound objects, box-box interaction**: corners already inside a box are pushed out,
  contact normals use the rotation of compound sub-boxes, edge-edge contacts run, and pairs that ignore each other's
  collisions still wake each other.
- **Floating objects**: the official placements of 177 vegetation objects in IJ and IT and one rifle in AS, the ones
  that need none of the patch's rebuilt terrain or partitions.

Each fix follows the same setting; Off runs the retail code and data. What was left out and why is in
`docs/LAUNCHER.md`. Credits:
[Trespasser v1.1 (117) Full Patch](https://www.trescom.org/download/trespasser-patch-v1-1-117-full/) by DreamWorks
Interactive, hosted by TresCom.
## Localization

**Languages** are built into the port: Gameplay > Language in the launcher picks one of English, Brazilian Portuguese,
French, German, Spanish, Russian or Italian. Every language has the whole text of the game: game text, the words on the
menu pictures, subtitles, the tutorial and the port's own panels; the voices, effects, music and videos stay the English
originals. Brazilian Portuguese also translates the launcher, at once; the other languages keep it in English
([Languages](#languages)).

### Languages

Languages are built into the PC port: nothing is downloaded or installed. The translated text is part of the executable,
and the launcher's Gameplay page has one Language setting.

| Language | Game text, menus and subtitles | Voices and videos | Launcher |
|---|---|---|---|
| English | English | English | English |
| Brazilian Portuguese | Brazilian Portuguese | English | **Brazilian Portuguese** |
| French | French | English | English |
| German | German | English | English |
| Spanish | Spanish | English | English |
| Russian | Russian | English | English |
| Italian | Italian | English | English |

The port completes the localizations where the releases of 1998 and the fan translations stop: the official
translations have no subtitles, the Russian strings and the German ones miss a few entries, and there is no Italian game
text. Everything else (the subtitles of four languages, the Italian game text, the words on the menu pictures, the
controls card, the objectives, the debug and cheat menus) was translated for the port. Localized audio and videos are
not distributed: the voices stay the player's own English files.

The words on the menu pictures (NEW GAME, RESUME, CANCEL, the Quit and Sound titles, the legal lines of the main screen)
are taken out of the player's own pictures at run time and set again in the language, in the same stencil face and
colours, hover and pressed states included; no picture of the game is shipped. The tutorial's subtitles name the
controls by the button or key of the device in use in every language. The game's own Show Subtitles option still turns
subtitles on and off.

#### Translation credits

| Language | Content | Source | Translation | GameStrings conversion |
|---|---|---|---|---|
| Brazilian Portuguese | game text, menu wording | official | DreamWorks Interactive | Nick3069 |
| French | game text, menu wording | official | DreamWorks Interactive | Nick3069 |
| German | game text, menu wording | official | DreamWorks Interactive | Nick3069 |
| Spanish | game text, menu wording | official | DreamWorks Interactive | Nick3069 |
| Russian | game text and subtitles | community | cynodesmus | |
| Italian | subtitles (v1.0.0, timings adjusted by hand) | community | KeyofBlueS | |
| English | caption timings, restored dialogue and its audio ([below](#subtitle-timing-and-restored-dialogue)) | community | KeyofBlueS | |
| All | subtitles of Brazilian Portuguese, French, German and Spanish; Italian game text; missing German and Russian strings; the menus' words where a release had none; the translations of the restored dialogue; the port's own interface | PC port completion | Trespasser Recompiled | |

The port's own translations are not attributed to DreamWorks Interactive, cynodesmus or KeyofBlueS. Where an official
text had an evident defect it was corrected: the French strings have every "è" and "ê" swapped in the converted file,
and the Spanish OK button and the Brazilian Portuguese Credits button of the 1998 menus show the wrong word.

Source preservation and hosting: the [TresCom](https://www.trescom.org/) community, from whose download pages these
come ([Brazilian Portuguese](https://www.trescom.org/download/brazilian-portuguese-official-translation-audio/),
[French](https://www.trescom.org/download/french-official-translation-audio/),
[German](https://www.trescom.org/download/german-official-translation-audio/),
[Spanish](https://www.trescom.org/download/spanish-official-translation-audio/),
[Russian game strings](https://www.trescom.org/download/russian-unofficial-translation-game-strings/),
[Russian subtitles](https://www.trescom.org/download/russian-fan-translation-subtitles/),
[Italian subtitles](https://www.trescom.org/download/italian-fan-translation-subtitles/)). Only the text of those
packages is used: no audio, menu picture, video or program. The About page lists the same credits. Czech subtitles, the
Fargus and Lost Jungle Russian translations and the Italian cutscene packages are not included. The licence of these
downloads is not stated ([LEGAL](docs/LEGAL.md)).

### Subtitle timing and restored dialogue

The data in this section comes from the *English Stream TPA Fix (Subtitle Timing Fix)* by KeyofBlueS, preserved and hosted
by [TresCom](https://www.trescom.org/download/10423/) (March 14, 2026). Its author's description: a `Stream.tpa` with
adjusted caption timing, which also restores previously cut dialogue lines.

What the port took from it:

- **Corrected caption timings.** Of the 402 voice captions of the retail `Stream.tpa`, 328 are corrected (309 only in
  timing, 19 also in line breaks or text); with the 3 captions the retail file lacked for audio it has and the 5
  restored records the canonical table holds 410 samples; the port applies the corrected captions to the English game
  and gives every other language the same temporal events, so a caption appears and ends at the same moment in English,
  Brazilian Portuguese, French, German, Spanish, Russian and Italian. Where the fix splits, merges or adds a caption
  line, the translations were split, merged or given the same pause. The timings of the Russian release, which used
  placeholder durations, were replaced.
- **Restored English dialogue audio.** The retail files lack the audio of four voice lines that the retail levels call
  (`VA24` and `VA34` in the `jr` level, `VA208` in `as2`, the tour guide in `be`) and hold only a short
  version of the Ray computer voice (`VCRAYCOMPUTER`, 10.4 s against 33.8 s with its dialogue). These five records, 4,159,690
  bytes of uncompressed PCM exactly as the fix stores them, are compiled into the executable and presented to the game
  as part of `Stream.tpa` in memory. The player's own file is only read; the audio the retail file has is never replaced
  except `VCRAYCOMPUTER`, and only when its bytes are the known retail ones.
- **Captions the retail file lacked for audio it has** (the phone operator, a diary line, "At center court...").
- The restored lines stay English; only their subtitles are translated. All restored dialogue is translated in every
  supported language (the translations of the restored lines are the port's own, marked as PC port completion).

What it did not take: the modified `Stream.tpa` itself is not distributed and nothing is copied at start-up. No external
translation or audio package is needed, and nothing is downloaded. The fix holds 69 more samples the retail file lacks
(14.5 MB) that no level of the retail game triggers; they are not included because nothing can play them. A restored caption is shown only when
its audio exists, in the player's file or in the embedded records.

Size: restored audio 4,159,690 bytes, its manifest 1,272 bytes, caption and timing text 119,189 bytes (the canonical
English captions 43,827 bytes, the Russian completion 69,780 bytes, the other completions 5,582 bytes); about 4.28 MB in
the executable (about 3.5 MB more in a release archive).

The developer tool `tools/stream_fix_pack.cpp` made `assets/restored_audio` and `assets/translations/en.subtitles.txt`
from the fix and the retail file; it is not part of the build, and a clean clone builds without the fix.

### Video subtitles

Gameplay > **Video subtitles** (key `video_subtitles`, **On** by default) shows the spoken lines of the videos in the
language chosen in Gameplay > Language: English, Brazilian Portuguese, French, German, Italian, Russian or Spanish.
There is no separate language for the videos.

| Video | Dialogue | Cues |
|---|---|---|
| `tpassintro.smk` (opening) | Hammond's narration | 16 |
| `newgame.smk` (after New Game) | the answering machine and Jill's message | 9 |
| `win.smk` (ending) | the answering machine and Jill's last message | 7 |
| `credits.smk` | music only | none |

- The subtitles are drawn by the port over the picture at the window's resolution, in the face of the game's own
  caption font, white with a dark outline, centred near the bottom of the picture (not the window), on at most two
  lines when they fit. The video files, their pixels and their audio are never changed.
- Each cue follows the frame the game's Smacker player shows, so subtitles stop with the video, end with it and are
  never left on the next screen; Skip Intro still skips the video and its subtitles.
- Only the retail files get subtitles: each timeline is tied to the file's size and the SHA-256 of its first 64 KiB.
  A replaced video (a mod) plays without them, and the log says `unknown replacement video, subtitles skipped`. The
  Russian, Spanish and Brazilian Portuguese releases' dubbed videos each have their own timeline (the dubs speak on their
  own timing); the words come from the chosen language, never from the timeline. `tools/smk_inventory.py` lists the
  videos with their sizes and hashes and `tools/smk_speech.py` derives the dubs' cue frames from their audio.
- Works with Direct3D 11 (HD video presentation and the game's own) and with the Software renderer (drawn at the
  software picture's size).

The cue boundaries were measured frame by frame on the Italian-subtitled upscaled cutscenes by KeyofBlueS, used
only as a timing reference; their frames match the retail files one to one. No video, frame, picture or audio from
them is included, and the build does not need them. The English text of the narration is the game's own captions
and the English Stream TPA Fix's; Jill's lines follow the *Trespasser Voiceover List 3.0* by tatu (TresCom) and the
retail audio. The Italian lines are those of the Italian reference; the other languages reuse the port's existing
translations of the same captions where they exist, and the rest was translated for the port.

## Supported game versions

| Release | Version | Windows | Linux |
|---|---|---|---|
| English retail (UK `Trespass_UK_116`, US `Trespasser_116d`) | 1.0.116 | Yes | Yes |
| Russian Fargus (`TRESPASSER_116D`) | 1.0.116 | Yes | Yes |
| Spanish (`TRESPASSER_S`) | 1.1.117 | Yes | Yes |
| Brazilian Portuguese | 1.1.117 | Yes | Yes |

The disc is recognised by file sizes and SHA-256, never by its name. The original executables are import inputs only.

**Import Existing Installation** takes the same files from folders instead of an image: the disc copied to a folder, or an installation, with no ISO needed. Each file must have the retail bytes, wherever and however it is named; nothing in the folder is run or changed. An installation that keeps its levels on the CD, was patched to 1.1 or carries Trespasser CE's files is incomplete on its own: the launcher names the missing files and **Add the Disc's Folder...** completes it with a folder copy of the original disc. The guest image is always made from the retail `tpassp6.exe`; Patch 1.1, CE and other modified executables are never used. See [LAUNCHER](docs/LAUNCHER.md#import-existing-installation). No demo or total conversion is supported as a game version; community levels are played from the [Custom Levels](#custom-levels) page. See [GAME_VERSIONS](docs/GAME_VERSIONS.md).

The Windows and Linux executables in v0.1.7 carry the same three lifted builds: `lift116` serves English (1.0.116) and Russian Fargus (1.0.116), `lift_es117` serves Spanish (1.1.117), and `lift_ptbr117` serves Brazilian Portuguese (1.1.117). The installed version selects the active lift, and Linux also maps the lifted MSVCIRT module shared by all four releases.

All four versions pass the headless first-frame boot tests on Linux. Full gameplay, interface, audio and input on real Linux hardware still require manual validation. (The earlier published **v0.1.0** Linux AppImage predated this parity fix and ran English and Russian only.)

## Windows installation

Windows 10 (1903 or later) or Windows 11, 64-bit. From v0.1.7 the Windows program is native 64-bit (x64); the releases up to v0.1.6 were 32-bit (x86). Each release also carries the same ZIP under a `windows-x86` name, so that the updater of the 32-bit releases can move an installation to the 64-bit program; `game`, `user_data`, `logs` and custom levels are kept. That upgrade has been tested on synthetic installations with the same download, staging and install steps, not with the published v0.1.6 helper itself. If it is interrupted while files are being replaced (power loss, the helper being killed) and the program no longer starts, extract the new ZIP and copy its files over your installation folder.

1. Download **JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip** from the [latest release](https://github.com/saulob/jurassic-park-trespasser-recomp/releases/latest) and extract it into a writable folder.
2. Run **trespasser_recomp.exe**, keeping `trg-updater.exe` beside it.
3. On the **Play** page choose **Import Disc Image...** and select your own Trespasser `.iso` disc image, or **Import Existing Installation...** and select the folder of the game you already have (a copy of the disc, or an installation). Both are only read.
4. When Play says the game is ready, press **PLAY**.

**Updating.** The launcher offers newer releases and installs them in place, including the move from a 32-bit installation (v0.1.6 or earlier) to the 64-bit program. If it does not update, extract the new ZIP and copy its files over the same files of your installation folder: `game`, `user_data` and `logs` are not in the package and are kept ([release notes](docs/RELEASE_NOTES_v0.1.7.md#native-windows-x64)).

The Windows executable is not code-signed, so SmartScreen may warn on the first start; choose **More info**, then **Run anyway** if you downloaded it from this repository's releases.

## Linux and Steam Deck (Experimental)

*Jurassic Park: Trespasser* was released for Windows in 1998. This recompilation also offers a native **x86_64 Linux executable**, distributed as an **AppImage**. It uses **no Wine and no Proton**.

- **Vulkan** is the Linux GPU renderer; Software is the fallback. If Vulkan cannot start, the run falls back to Software and says why.
- **AppImage**: make it executable and run it. Without FUSE it extracts itself and runs automatically (`APPIMAGE_EXTRACT_AND_RUN=1` forces that).
- **Import** your disc image or an existing installation from the launcher's Play page, as on Windows.
- **`game`, `user_data` and `logs`** live next to the AppImage file, never inside it.
- **Controllers** work through SDL3, including Steam Deck glyphs; the launcher is usable with a gamepad and has a built-in file browser when `zenity` or `kdialog` is missing.
- **Updates** replace the AppImage itself after checking its SHA-256, and restart it.
- **Requirements**: 64-bit x86 Linux with glibc 2.31 or newer, an X11 or Wayland desktop, and a Vulkan 1.1+ driver for the Vulkan renderer.

**Steam Deck** support is experimental and uses the same AppImage: add it with **Games > Add a Non-Steam Game to My Library**. It has **not been validated on Steam Deck hardware**, and it is not Steam Deck Verified. See [docs/LINUX.md](docs/LINUX.md) and [docs/LINUX_PARITY.md](docs/LINUX_PARITY.md).

Verified limits on Linux in v0.1.7:

- Linux support is still experimental, and the Steam Deck has not been validated on physical hardware.
- The Linux build shares the 64-bit host, the GPU meshes and the stable terrain of the Windows program, but this release has not been played on Linux: those paths are covered by headless tests, and the Vulkan pixel tests were run on Windows only.
- The HD video presentation of the Windows host is in the Linux build (Vulkan) but has not been validated in play; the Software renderer plays the original videos with subtitles.
- Real Vulkan GPU validation is not available in WSL (the Vulkan suites report SKIPPED there, which is not a pass); Software rendering is validated in the headless environment, and real desktops, GPUs, audio devices and controllers still need manual validation.

### macOS (Apple Silicon, experimental)

The same native host also builds from source on Apple Silicon Macs (arm64), with Vulkan through MoltenVK and the same launcher. There is no packaged macOS release yet; see [docs/MACOS.md](docs/MACOS.md) to build it.

## Known limitations

- **No validated high frame rate.** VSync Off presents without waiting for the monitor (with tearing, where the system supports it; not yet validated in a game run), but there is no 120 FPS guarantee.
- **"HD" means the front end, loading screens and videos**, not a texture pack; the 3D world uses the original textures.
- No dedicated ultrawide HUD, no HDR, no vibration, no mods other than custom levels, no custom waypoints.
- **Custom levels:** not every community level is supported, Ready is a scanner result, not a play-through, and Limited Compatibility levels play without what the port lacks. Some Trespasser CE features are not implemented ([Custom Levels](#custom-levels)); encrypted, multi-volume and RAR 1.5 archives must be extracted and imported as a folder.
- Windows Vulkan is selectable but D3D11 is recommended.
- The 64-bit Windows program was played by the maintainer during development with Direct3D 11 and Vulkan; the items still marked pending in [X64_MIGRATION](docs/X64_MIGRATION.md#5-remaining-work-in-priority-order-pending) (for example HD videos and the 1.0.116 GPU software polygons in play) are not confirmed.
- The Windows executable and updater are unsigned.

See the [v0.1.6 release notes](docs/RELEASE_NOTES_v0.1.6.md#known-limitations), the [v0.1.5 release notes](docs/RELEASE_NOTES_v0.1.5.md#known-limitations), the [v0.1.4 release notes](docs/RELEASE_NOTES_v0.1.4.md#known-limitations), the [v0.1.3 release notes](docs/RELEASE_NOTES_v0.1.3.md#known-limitations), the [v0.1.2 release notes](docs/RELEASE_NOTES_v0.1.2.md#known-limitations), the [v0.1.1 release notes](docs/RELEASE_NOTES_v0.1.1.md#known-limitations) and the [v0.1.0 release notes](docs/RELEASE_NOTES_v0.1.0.md#known-issues-and-limitations) for the full list.

## Bug reports

Use the launcher's **Bug Report** page: describe the problem, choose a log and press **Send report**; **Open preview** shows exactly what goes out, and nothing is sent until you confirm ([BUG_REPORTS](docs/BUG_REPORTS.md)). You can also open an [issue](https://github.com/saulob/jurassic-park-trespasser-recomp/issues) with the newest log from `logs`. For Linux problems add your distribution, GPU and driver, and on a Steam Deck whether you used Desktop or Gaming Mode.

## Downloads

Get the published release files from the [latest release](https://github.com/saulob/jurassic-park-trespasser-recomp/releases/latest) page. From v0.1.7 the Windows package is x64; the Linux build is x86_64.

v0.1.7 release assets:

| Platform | File | Checksum |
|---|---|---|
| Windows 10 (1903+) / 11, 64-bit | `JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip` | `JurassicParkTrespasserRecompiled-v0.1.7-windows-x64.zip.sha256` |
| Linux x86_64 / Steam Deck (experimental) | `JurassicParkTrespasserRecompiled-v0.1.7-x86_64.AppImage` | `JurassicParkTrespasserRecompiled-v0.1.7-x86_64.AppImage.sha256` |

The release also carries `JurassicParkTrespasserRecompiled-v0.1.7-windows-x86.zip`: the same 64-bit ZIP, byte for byte, under the name the updater of the 32-bit releases asks for. Download the `windows-x64` file for a new installation.

No game files are in the downloads.

## Security

SHA-256 checksums for v0.1.7 are published alongside the release artifacts.

For **v0.1.6**, the per-file table is in the [v0.1.6 release notes](docs/RELEASE_NOTES_v0.1.6.md#checksums). The four final v0.1.6 files (the Windows ZIP, `trespasser_recomp.exe`, `trg-updater.exe` and the Linux AppImage) were checked on VirusTotal by the maintainer and passed: [ZIP](https://www.virustotal.com/gui/file/7bd0560e35e15d81d35813b4850732953405210cf9eb02d4fc3379a1b5f228d3), [EXE](https://www.virustotal.com/gui/file/defada189a0bf426e828db80eb75acb6f92c48d3c02988ed6dcefdbb3392b00b), [updater](https://www.virustotal.com/gui/file/65c2ad96070e8a7952bf6da4ddb79b7f7c43ccd3a87b6d287e6721c4a5ce2472), [AppImage](https://www.virustotal.com/gui/file/24fd35d726787e0b6630ed553b054a81a9d47a431b8b13ef5ff05a9a0d50d6e0). A clean scan is an additional verification step, not an absolute guarantee of safety: verify the SHA-256 values before running a file, and download only from this repository's Releases page. Earlier builds prepared for v0.1.6 were never published; see [RELEASE_SECURITY](docs/RELEASE_SECURITY.md#v016-antivirus-investigation).

For the published **v0.1.0** release, the four files (the Windows ZIP, `trespasser_recomp.exe`, `trg-updater.exe` and the Linux AppImage) were scanned on VirusTotal with no detections: [ZIP](https://www.virustotal.com/gui/file/4b677fb36519f63221ff25dffd5b5a50a250672db56658b07865810649bc1a36), [EXE](https://www.virustotal.com/gui/file/52b4dc10c9da024b1c10ef152615f1235d21301f9bcacf0d1d6f742f91c0d7fd), [updater](https://www.virustotal.com/gui/file/ba019e55a195d234c8f6b02e6f2bc2dc04aeb0df27ac3aa3570c29cb514c4be6), [AppImage](https://www.virustotal.com/gui/file/eb4e8d6308fa41407b503668e59536c387da654baf0ffa87bc88b2e4447856d9). A clean scan is an additional signal, not a guarantee of safety: verify the SHA-256 and download only from this repository. The full v0.1.0 table is in the [v0.1.0 release notes](docs/RELEASE_NOTES_v0.1.0.md#security-and-virustotal); See also [RELEASE_SECURITY](docs/RELEASE_SECURITY.md).

## How it works and building

### How it works

- The lifts were made from the retail builds (1.0.116 Pentium Pro, and the Spanish and Brazilian 117 builds) with
  [pcrecomp](https://github.com/sp00nznet/pcrecomp), which recovers the functions in `.text` and lifts them to C. They
  are project artifacts (`lifts\`); the original executables are development inputs only and are not required to
  install, build or play the recomp.
- The host is one program, `trespasser_recomp.exe`, that carries every lift and runs the lifted C of the selected game
  version in place of `.text`. From v0.1.7 it is 64-bit on Windows and Linux: the 32-bit game lives in the host's own
  4 GB window and its imports are served by the host. The Windows releases up to v0.1.6 were a 32-bit host that maps the
  guest image at `0x00400000` and forwards its imports to the Windows DLLs; it remains buildable as a reference.
- `SelfMod`, the self-patching rasteriser section, runs as lifted C in the 64-bit program and as the original machine
  code in the 32-bit one.

[ARCHITECTURE](docs/ARCHITECTURE.md) lists exactly which parts are recompiled, which are
original code, and which are Windows.

### Quick start

```powershell
.\tools\build.ps1 -Run     # builds what is out of date, then opens the launcher and the game
.\tools\build.ps1          # builds only
```

Nothing that is already current is redone, so the same command is the normal way to build and to play.
`.\tools\run.ps1` is an optional shortcut that starts the existing build without checking for changes.

The build needs no game files. To play, import your own disc image or existing installation from the launcher's Play page. Details, options and
what to do when a run stops: [BUILD](docs/BUILD.md).

### Layout

```
config/        profiles, guest maps, decoder fixups, extra entry points (lift development)
lifts/         the lifted builds (tar.xz) and their manifest
tools/         lift generation (maintainers), checks and build scripts
src/host/      the runtime host (hand-written)
src/recomp/gen* lifted C unpacked from lifts/ by CMake (ignored by Git)
launcher/      the launcher: pages, disc image reader, installer (C++)
assets/        launcher header art, sponsor heart, page icons and the translated text (assets/translations)
packaging/     third-party licence notices
src/common/    settings file and display arithmetic shared by host, launcher and tests
docs/          ANALYSIS, ARCHITECTURE, BUILD, CONTROLS, LAUNCHER, LEGAL, REFERENCES, user-data
external/      pcrecomp checkout (fetched, ignored by Git)
game/          your installed game files (ignored by Git)
user_data/     next to the program: settings and saves (never in a release;
               build\user_data for tools\build.ps1 -Run)
analysis/      regenerated analysis output (ignored by Git)
logs/          one log per run (ignored by Git)
```
### Testing

`.\tools\test.ps1` is the one command that validates the whole project on both platforms. It builds only the test
programs (incrementally), runs every Windows suite, then the Linux gate inside WSL (it uses the `UbuntuBuild` distribution, converts the
repository path with `wslpath` and runs `tools/test-linux.sh` itself: no WSL terminal, no `.sh` by hand), then compares the two
feature by feature against `tests\feature_contract.json`. It ends with `ALL TESTS PASSED` or a list of what failed (exit code 1):

```powershell
.\tools\test.ps1                    # Windows gate, Linux gate in WSL, Windows/Linux feature parity
.\tools\test.ps1 -WindowsOnly       # the Windows half only (-SkipLinux is the same); parity is then not evaluated
.\tools\test.ps1 -LinuxOnly         # the Linux half only
.\tools\test.ps1 -LinuxDistro UbuntuBuild   # the WSL distribution (UbuntuBuild, Ubuntu 20.04, shared by all projects, is the default)
.\tools\test.ps1 -Sanitize          # Linux-specific suites under AddressSanitizer + UndefinedBehaviorSanitizer (separate, slower)
.\tools\test.ps1 -Build             # build the test programs incrementally, then exit (no suite, no Linux gate)
.\tools\test.ps1 -List              # the sections and suites, nothing is built or run
.\tools\test.ps1 -Filter cheats     # only suites whose section, name or description contains the text
.\tools\test.ps1 -Detail            # also show the output of passing suites
.\tools\test.ps1 -Release           # also validate the release artifacts already in dist\ (never packages)
.\tools\test.ps1 -Full              # water_tests without --quick (about five minutes more)
.\tools\test.ps1 -TestJobs 2 -BuildJobs 2   # more jobs by hand (or JPT_TEST_JOBS and JPT_BUILD_JOBS)
.\tools\test.ps1 -Sequential        # diagnostic: one suite at a time in strict list order
.\tools\test.ps1 -Resume            # go on after the last suite that passed, only with the same sources and parameters
```

Every run finishes on a busy desktop: one suite and one compiler at a time, the Windows half before the Linux half. There are
no RAM limits or waits; a stage ends only on its own result, its time limit or a real failure (for example an allocation error).
Every row shows the progress, the ETA and the finish time, from the durations kept in `build\test-history`
(ignored by Git). `-Resume` reads the checkpoint there and refuses when anything that could change a result differs.

It is headless: it never starts the game or the launcher, opens a window, reads a controller, plays audio or uses the
network (the Linux half runs on SDL's dummy drivers), and it works from any folder. Without WSL the Linux rows are BLOCKED, never
PASS, and the run fails. The feature parity lists every feature as global (the same on both platforms), Windows-only or
Linux-only, with a status per platform (PASS, FAIL, BLOCKED with the reason, PLATFORM_ONLY with the reason); a global feature that
differs fails the run. It checks that every test target, script and tool is wired in, that every
supported build, language, cheat and setting has its row, and that no suite changed the working tree. A suite that
needs game data that is not installed says so (`DATA UNAVAILABLE`, or a skipped part in the summary); it is never
reported as a pass. [Building](docs/BUILD.md#headless-tests) lists what each suite covers.

## Sponsoring

Jurassic Park: Trespasser PC is maintained and developed in my free time. If you enjoy the project or find it useful, consider supporting its continued development.

<p align="center">
<a href="https://github.com/sponsors/saulob" target="_blank"><img src="https://img.shields.io/badge/GitHub%20Sponsors-Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white" alt="GitHub Sponsors"></a>
</p>

## Credits

- *Jurassic Park: Trespasser* by DreamWorks Interactive (1998). This is an unofficial fan project, not affiliated with or endorsed by DreamWorks, Universal or EA, and it contains no game files.
- Built on [sp00nznet/pcrecomp](https://github.com/sp00nznet/pcrecomp), following the reconnaissance of [sp00nznet/trespasser](https://github.com/sp00nznet/trespasser).
- Trespasser CE, CE Patcher Large Version, Trespasser Mod Manager and the official v1.1 patch: see the credits in [Trespasser CE-inspired improvements](#trespasser-ce-inspired-improvements) and [Official Trespasser v1.1 build 117 fixes](#official-trespasser-v11-build-117-fixes).
- Translations, subtitles and the restored dialogue: see [Translation credits](#translation-credits) and the [TresCom](https://www.trescom.org/) community.
- [TRG Launcher](https://github.com/TekRantGaming/trg-launcher), SDL3, Dear ImGui, Intel ASSAO, FFmpeg, OpenSSL and the other libraries listed in [docs/LEGAL.md](docs/LEGAL.md) and [docs/REFERENCES.md](docs/REFERENCES.md); their licences are in the `licenses` folder of the Windows ZIP.
- Everyone who tested the port and sent logs.

## License

See [docs/LEGAL.md](docs/LEGAL.md) for the legal notes, the third-party components and their licences ([THIRD-PARTY-LICENSES.txt](packaging/licenses/THIRD-PARTY-LICENSES.txt)). The game, its assets and the third-party translation packages are not covered by this project and are not included.
