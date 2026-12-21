# Launcher, display and graphics

`trespasser_recomp.exe` opens the launcher before the game, in the same process, and runs the lifted build of the version you play. Pages: Play, Custom Levels, Display, Graphics, Gameplay,
Controls, Cheats, Bug Report and About. There is no online or multiplayer page.

## Architecture

The launcher is the one of Dragon's Crown Pro PC and 13 Sentinels: Aegis Rim PC.
[TRG Launcher](https://github.com/TekRantGaming/trg-launcher) 1.1.0 with their patch series
(`launcher/patches/trg-launcher`, the 19 patches of 13 Sentinels and the scrolling sidebar), in an SDL3 window with an SDL renderer (Direct3D 11, or
SDL's software renderer when it is unavailable) and Dear ImGui's SDL3 backends. The host, placement, header art, page icons, Play gate and page layout are their files
with this port's names. SDL 3.4.20, Dear ImGui and TRG are fetched by `tools\build.ps1` at the commits
in `config/launcher_deps.txt` into `external\` (not committed); SDL is built as a static library, since MSVC x86 has
no SDL package. TRG's downloader is built for the update check and the update download; the launcher makes no other request unless you press Send report or Refresh on the Bug Report page ([Updates](#updates), [BUG_REPORTS](BUG_REPORTS.md)). Only one SDL window and one ImGui
context exist at a time, and all of SDL is shut down (`SDL_Quit`) before the game's window and Direct3D 11 device
exist; the game starts SDL again on its own thread (docs/ARCHITECTURE.md, Platform).

The launcher window's renderer is its own choice and does not touch the game's. On Windows it tries Direct3D 11 first and
falls back to the software renderer; on Linux it takes SDL's first working renderer, then the software one. `d3d11.dll` and
`dxgi.dll` are pinned in the process before the device exists, because SDL unloads them right after the device's last
Release while a driver thread may still be returning through them (the NVIDIA shutdown crash of the sibling ports); if they
cannot be pinned, Direct3D 11 is skipped. The log shows `renderer=... fallback=... pinned_modules=...`, the VSync outcome
and, once, a loop sample after the window has been visible for five seconds. Frames are capped at 60 a second by a deadline
pacer that sleeps between frames, wakes for input and does not draw while the window is minimised; the software renderer's
simulated VSync is turned off so that it cannot slow the loop. Imports and other tasks run on their own threads.

### Recovery without graphics support

Opening the launcher does not depend on being able to run the game. Each renderer is tried on a window of its own: pin, window,
renderer, a texture with a clear, a draw and a present, then Dear ImGui's backends. A failure at any of these, or in the
launcher's own first frame, releases what was opened and moves on to the software renderer. The log has one `startup:` line per
step (requested, tried, failed with its reason, effective).

| `--launcher-renderer` | Tried |
|---|---|
| `auto` (default) | Windows: Direct3D 11, then software. Linux: SDL's first working renderer, then software |
| `software` | software only; graphics card detection (Direct3D, Vulkan) is skipped |
| `direct3d11` | Direct3D 11 only (Windows) |

```
trespasser_recomp.exe --launcher --launcher-renderer software
```

The option holds for that run, is never saved and does not change the game's `renderer`. On Linux the software renderer asks for
X11 (or XWayland), because SDL presents software frames through an accelerated texture on Wayland; with no X server it stays on
Wayland and still needs a working driver there. `SDL_VIDEO_DRIVER` set by the player wins.

A graphics card list that cannot be made (no Vulkan, no adapter, a failed instance or enumeration) leaves the Graphics page usable:
it says so, keeps the saved card and anti-aliasing, and the log has `startup: gpu enumeration result=... reason=...`. Failures
are handled from return codes; a driver that crashes the process cannot be caught this way, which is what
`--launcher-renderer software` is for.

What differs, because the game differs: the game window is the host's Win32 window, so the Monitor list is the one
that window uses (primary first, then the system's order); images are decoded with SDL's own `SDL_LoadPNG` instead of
libpng; the launcher's `[launcher]` lines go to the host log; the update check is TRG's, as in the other ports, there is no separate game process and no
online page.

On Linux the same sources are built into `trespasser_recomp` (`cmake/JptLinux.cmake`, [LINUX.md](LINUX.md)). The platform seams are
small: `launcher/os_file.cpp` (random reads and part-file writes), `launcher/pe_resources.cpp` (the Russian release's string table
without Win32's resource functions), `launcher/system_info.cpp` (the Vulkan device list instead of DXGI), `src/common/jpt_monitors_sdl.c`
(SDL displays for the Monitor list), `launcher/file_picker.cpp` (zenity or kdialog present on the PATH) and `jpt_port_folder` for
the folder the program lives in. The Direct3D 11 renderer is not offered there; all four supported releases are playable in v0.1.7 (any release without a lifted build would be listed as not playable yet).

| Path | Purpose |
|---|---|
| `launcher/launcher.cpp` | pages, Play flow, start-up decision, `jpt_launcher_run` (C entry, `jpt_launcher.h`) |
| `launcher/host.cpp`, `displays.h`, `placement.h` | the launcher window: SDL3, SDL renderer, Dear ImGui, F11, placement |
| `launcher/header_art.cpp`, `page_icons.cpp`, `options.cpp` | header art placement, sidebar icons (nanosvg), page model and labels |
| `launcher/iso9660.cpp`, `is_cabinet.cpp`, `inflate.cpp` | the disc image reader, the InstallShield 5 cabinet of the Russian disc, raw DEFLATE |
| `launcher/game_files.cpp`, `game_manifest_<id>.inc` | the game versions ([GAME_VERSIONS](GAME_VERSIONS.md)), their files and digests, the installed versions, Remove, SHA-256 (CNG) |
| `launcher/game_install.cpp` | Import game: identity, plan, staging, digest check, repair, activation, rollback |
| `launcher/settings.cpp` | the pending view of `trespasser.ini`; the game's registry value InvertMouse |
| `launcher/user_data.cpp` | the portable `user_data` root, `PortFolder()`, the migration of the old `user` folder ([user-data](user-data.md)) |
| `launcher/system_info.cpp` | the graphics cards (`src/common/jpt_gpu.c`) and their real MSAA levels |
| `assets/launcher/` | header art, sponsor heart, page icons with `SOURCES.md` (README.md there) |
| `src/common/` (C) | `trespasser.ini` parsing and writing, render sizes, presentation, monitors, user files: shared by host, launcher and tests |
| `src/host/widescreen.c` | the gameplay mode and the Hor+ camera |
| `launcher/launcher_renderer.h`, `graphics_cards.h` | the launcher window's renderer choice and fallback; the Graphics page's card list |
| `tests/launcher_tests.cpp`, `tests/launcher_startup_tests.cpp` | headless tests (docs/BUILD.md) |

## Folders

| Folder | Holds | Default |
|---|---|---|
| game | the installed versions in `versions\<id>\` (an installation made before versions existed stays directly in it), never written by the port at run time | `game\` next to the program (`--game`, `TRESPASSER_GAME_DIR`; development builds and `tools\build.ps1 -Run`: the repository's `game\`) |
| user data | `launcher\trespasser.ini`; `saves\`: `recomp-registry.txt` (the game's registry), `SAVEGAME.*`, level swap files ([user-data](user-data.md)) | `user_data\` next to the program (`--user_data_root`, `TRESPASSER_USER_DATA_ROOT`; `build\user_data` with `tools\build.ps1 -Run`) |
| logs | one `trespasser_recomp_NNN.log` per run | `logs\` next to the program (`--log-dir`, `--log-file`; development builds: `build\logs\`) |

The game builds its save and swap paths from the registry value `Installed Directory` and reads its data from
`Data Drive`\data. The host answers `Installed Directory` with the selected version's saves folder
(`user_data\saves` for English 1.0.116, `user_data\versions\<id>\saves` for the others) and `Data Drive` with the
selected version's folder, so saves never land in the installed game. At start, the old flat `user\` folder is moved into `user_data`
([user-data](user-data.md)), and `recomp-registry.txt` and `SAVEGAME.*` of an even older layout are copied (not moved)
from `game\` to `user_data\saves` when it has no file of that name.

## Start-up

| Game files | Show this launcher | Result |
|---|---|---|
| missing or invalid | any | the launcher opens |
| ready | On (default) | the launcher opens; PLAY starts the game |
| ready | Off | the game starts directly |
| ready | any, with Shift held or `--launcher` | the launcher opens |
| ready | any, with `--skip-launcher` | the game starts directly (a skip wins over Shift, as in the other ports) |

`--dry-run` never opens it. When its window cannot be opened, a system message box says why, the program ends with exit code 1
and the game is not started; `--skip-launcher` and Show this launcher Off still start it directly.

The host reserves the game's fixed address range by restarting itself before anything loads
(`native32_hold_range`): `0x00400000` up to the largest guest image of any lift the program carries (their `SizeOfImage`
in `config/`, generated into `src/host/profiles`), whatever is installed, so a version imported in the same run maps. The
range is held even with nothing installed, so no second process is started after an import.

## Pages

The header reads **JURASSIC PARK: TRESPASSER** over `RECOMPILED · v<version> · BY SAULOB`, over the header art.
The sidebar has the other ports' icons and gets its own scroll bar when the pages do not fit (mouse wheel, keyboard and controller focus; the selected page is kept in view); the footer has the hints, **Sponsor on GitHub** (with the heart, left of Quit,
opening `https://github.com/sponsors/saulob` in the browser and nothing else), Quit, Save and PLAY.

| Page | Rows |
|---|---|
| Play | status card, Game version (with more than one installed), Game files (Import Disc Image, Import Existing Installation, Add the Disc's Folder for an incomplete one, Reinstall, progress and Cancel), Remove version, Show this launcher |
| Custom Levels | Import ZIP / 7z / RAR, Import Folder, Link External Folder and their outcome (reason, Bug Report, Close), Installed levels (N) and their order (newest, oldest, name), listed off the UI thread behind `Loading custom levels...` (imports show their phase, percentage and Cancel in place of the import buttons), one row per level, the start level first: name, scene, where it comes from (Imported Archive, Imported Folder, External Folder and its path), status in its colour (Ready in green, Limited Compatibility in yellow, Invalid / Unsafe in red, Folder unavailable) and Compatibility details with each reason and its kind; Play when Ready, Play Anyway when Limited Compatibility or when a Ready level leads to such levels (Compatibility Warning: the reasons, Cancel by default, Play Anyway for that start alone; mouse, keyboard and controller), nothing that starts an Invalid / Unsafe level; Readme when it can be played; Bug Report, the compatibility report, when it is not Ready (this session's log, [CUSTOM_LEVELS](CUSTOM_LEVELS.md#compatibility-report-and-bug-report)), Readme (only with instructions; opens the original file in the system's application), Open Folder, Delete for an imported package; Rescan and Unlink for a linked one, Relocate Folder and Unlink when its folder is gone ([CUSTOM_LEVELS](CUSTOM_LEVELS.md#linked-folders)) |
| Display | Display mode, Window size, Monitor, Aspect ratio, Presentation |
| Graphics | Renderer, Graphics card, Render resolution, VSync, Frame rate limit, World detail, Field of view, Anti-aliasing, Ambient occlusion, Fog, Shadows, Water refraction, Enhanced sky, Texture filtering |
| Gameplay | Language, Enable Minimap, Enable Compass, Enable Waypoints, Skip Intro, Video subtitles, Frame rate in title, Frame counter, Render resolution in title; Trespasser CE: Dual stow, Active AI |
| Controls | Gamepad (the controller connected now and its status, Controller glyphs, Look sensitivity X/Y, Invert look Y, Stick and Trigger deadzone); Gamepad controls (what every button does with the current bindings, in the shown glyph style); Gamepad bindings (one per action, Gamepad defaults); Keyboard & Mouse (Mouse sensitivity, Invert mouse, then every action with the keys the game loads from its `KeyMap`, including the mouse combinations for the hand); Port hotkeys (Quick Save and Quick Load, which can be changed, then the fixed ones; [CONTROLS](CONTROLS.md)) |
| Cheats | Movement Speed, Jump Height, Invulnerability, Infinite Ammo, Freeze Dinosaurs, Super Health, Noclip, Stealth Mode, Fly / Free Camera: what every session starts with ([Cheats](#cheats)) |
| Bug Report | description, one scrubbed game log, Open preview, Send report with a confirmation, My Reports ([BUG_REPORTS](BUG_REPORTS.md)) |
| About | Sponsor card, description and credits, Translation credits, folders, settings file, Reset settings, logs folder, port version, game, renderer, platform, libraries, repository link |

## Updates

The launcher checks GitHub Releases for a newer port when it opens (`https://api.github.com/repos/saulob/jurassic-park-trespasser-recomp/releases/latest`) and
shows a banner above the page with **Download**, **Retry** and **Restart to update**. The pattern is the one of Dragon's Crown Pro PC and 13 Sentinels: Aegis Rim PC
(`launcher/update_config.cpp`, `launcher/updater/`):

* the release must hold the ZIP and its `.sha256` that `tools\package-release.ps1` writes (Linux: the AppImage and its `.sha256`). Their names come from `config/release.json` and the project VERSION only: the launcher, the packaging script and `tools\verify-release.ps1` all read that file; only github.com release hosts over https are followed, with size, time and redirect limits;
* the download is checked against the `.sha256`, unpacked into a staging folder and validated: no unsafe or protected path (`user_data`, `saves`, `game`, `versions`, `logs`, `cache`, `trespasser.ini`, `recomp-registry.txt`, disc images, ...), and every file the installed updater requires (`trespasser_recomp.exe`, `trg-updater.exe`);
* **Restart to update** saves the launcher settings, closes the launcher and starts `trg-updater.exe` (built next to the program), which waits for the program to exit, replaces the files with a rollback journal and starts the new `trespasser_recomp.exe --launcher`. Another live game session or launcher window of the same installation blocks the install, and the launcher says which one (a process that already exited never does; the helper also rolls back if a running program still locks a file). The helper takes a lock per installation folder, so two updates of one installation never run together: a second one waits up to two minutes and then stops without changing anything;
* the player's game files, saves, settings, logs and caches are never in a package and never touched. On Linux the AppImage file (`$APPIMAGE`) itself is replaced and restarted; outside an AppImage automatic installation is unavailable and the banner says so.

**Releasing (Windows).** `.\tools\package-release.ps1` (or `.\tools\package.ps1`) builds the 64-bit Release, stages `trespasser_recomp.exe`, `trg-updater.exe`, the x64 Visual C++ runtime DLLs, `assets\`, `README.txt` and `licenses\`, verifies the folder, writes `dist\<asset>-v<version>-windows-x64.zip` (one root folder of that name) and its `.sha256`, and verifies the ZIP itself (name, structure, version of the program, no player or game files, no stray DLLs or programs, checksum). Upload both files to the GitHub release `v<version>`; nothing is published by the script. `.\tools\verify-release.ps1 -Path dist\<asset>.zip` repeats the check. A 64-bit installation never installs a package whose program is not x86-64.

**Upgrading 32-bit installations.** The published 32-bit launchers (up to v0.1.6) only ask for a `windows-x86` ZIP, so the package script also writes the `windows-x64` ZIP under that name (`windows_bridge_suffix` in `config/release.json`), byte for byte, with its own `.sha256`. Upload all four Windows files. A 32-bit launcher that installs it replaces every program file of its package with the 64-bit one and starts the new program, which accepts the old command line; the installed 64-bit launcher then asks for `windows-x64` only. A failed replacement or restart rolls back to the 32-bit installation. On a Windows that cannot run 64-bit programs the helper, itself 64-bit, does not start and nothing changes. A replacement cut off midway (power loss, the helper killed) can leave 32-bit and 64-bit files mixed; copying the package over the folder repairs it.

Test overrides (never set by the game; ignored unless `JPT_UPDATE_TEST` is exactly `1`, and the package address policy is never relaxed, so the package still comes from the GitHub release hosts): `JPT_UPDATE_TEST=1` with `JPT_UPDATE_TEST_CURRENT_VERSION`, `JPT_UPDATE_TEST_RELEASE_JSON` and `JPT_UPDATE_TEST_ASSET_SHA256`.
Tests: `update_tests`, `update_network_tests` (scripted loopback server), `update_helper_tests` (the real helper process).

## Play

The card shows **Ready to play · English · Build 116** with the game's language and its release; **Game not installed**, **Invalid game files** with the reason, or, for a version the port cannot run
yet, why (see [GAME_VERSIONS](GAME_VERSIONS.md)). With more than one version installed, **Game version** chooses which
one Play starts (setting `game_version`; empty: the first ready one the port runs). A selected version that is removed
or broken is replaced by another ready one. The launcher's own language stays the one chosen in Gameplay. PLAY saves the pending settings once ("Settings saved. Starting game..."),
closes the launcher and the game starts. The launcher hides its window before it releases anything, and on Windows checks that the window is
gone, removes it if SDL left it, and logs which. On Windows a handoff window in the launcher's place and colours ("Starting game...",
"Loading <package>..." and the real start-up phases, with a spinner) shows until the game window is shown; a start that fails before it
says so there until it is closed, and the log has `[launch] failed stage=... reason=...`. It is refused, with the reason, while the files are not ready or an install
runs; a failed save keeps the launcher open. **Save** writes without starting; **Quit** (Alt+F4) closes without saving.

## Import game

The Play page has two sources. **Import Disc Image...** opens the file dialog for the player's own disc image (`.iso`).
**Import Existing Installation...** opens a folder dialog for the game the player already has on disk: the disc copied to a
folder, or an installation (see [below](#import-existing-installation)). When the selected version's files are no longer valid
the buttons read **Reinstall from Disc Image...** and **Reinstall from Existing Installation...**. The disc is recognised by the
SHA-256 of one data file that differs in every version (never an executable) and by the presence of every file of that version,
never by its file name, folder name or volume label ([GAME_VERSIONS](GAME_VERSIONS.md)).

| Disc | Version | Installed into |
|---|---|---|
| English retail, UK (`Trespass_UK_116`) or US (`Trespasser_116d`) | English · Build 116 | `game\versions\en-116` |
| Russian, Fargus (`TRESPASSER_116D`, InstallShield 5) | Russian · Build 116 | `game\versions\ru-116` |
| Spanish (`TRESPASSER_S`) | Spanish · Build 117 | `game\versions\es-117` |
| Brazilian Portuguese | Brazilian Portuguese · Build 117 | `game\versions\ptbr-117` |

Each version installs `guest.img` (the guest image, made from the disc's `tpassp6.exe` and checked against its pressed
SHA-256; no file named like an executable is installed), `MSVCIRT.DLL`, `SMACKW32.DLL`, `Processor.dll`, `Readme.txt` and
`data\`. The Russian disc keeps its menu art and `tpassp6.exe` in `setup/data1.cab`, read natively (`is_cabinet.cpp`,
`inflate.cpp`), restores its 8.3 names (`tpassi~1.smk` is `tpassintro.smk`) and adds `text\strings.dat` (the string table of
its `SETUP/TRESPASS.EXE`, read as resources only) and `text\tresp.ttf`. The original executables are import inputs only,
are not required to play, and are never copied, hashed or looked for afterwards; the installers, `setup/DirectX`, EA
registration and help files are never copied. A disc without the file the guest image is made from is refused
(nothing is installed). The manifests are
generated by `tools/make_game_manifests.py` from the discs (names, sizes and digests only).

**Steps** (on a worker thread, with progress and Cancel):

1. Read the volume descriptors and the whole directory tree (Joliet when present). Damaged records, unsafe names,
   loops and extents outside the file are refused. No mounting, no setup program, no external tool.
2. Identify: the profile's identity data file with its digest, and every file of that version present with its size (and its
   cabinet readable). A Trespasser disc no version matches is **Unsupported Trespasser build**: nothing is copied and
   its fingerprints (volume, executables with size, SHA-256 and what they are when known) go to the log.
3. A version that is already installed and ready is **Already installed**: nothing is copied and it is selected.
4. Check the free space, then copy each file into `versions\<id>.install-temp` through a `.part` file, computing its
   SHA-256 on the way. A file whose digest differs from the pressed one is damaged: it is taken from another installed
   version that has the identical file with the pressed digest, or the import stops as **Damaged disc image** with
   the files named. (The Brazilian image has five level files with one flipped bit each; importing English first
   repairs them.)
5. Check the staging folder like an installed version, then activate: rename the current `versions\<id>` aside, move
   the staging folder in, delete the old one.

Any failure or Cancel before step 5 deletes the staging folder and leaves every installed version as it was. If the
second rename fails, the backup is renamed back. The image is opened for reading only and never written.

### Import existing installation

The same installer, with folders as its source (`InstallFromFolders`, `launcher/game_install.cpp`). Nothing in a folder is run,
opened by the system or written: not the game's executables, setup programs, DLLs, batch files or `Autorun.inf`.

1. Every plain file below the chosen folders is listed (at most 8 levels and 60,000 files; links, junctions and other reparse
   points are never followed).
2. A version is identified by its identity data file and SHA-256, as on a disc, wherever the folder keeps it.
3. Each file of that version is taken from a copy with the pressed size and SHA-256: a data file by its name, the disc's place
   (`data/be.scn`, `setup/MSVCIRT.DLL`) or an installation's (`be.scn` or `menu/loader.ddf` at the root) first; the guest image and
   the Russian text source by their bytes alone, whatever their name (an installation calls `tpassp6.exe` `trespass.exe`). The
   Russian cabinet `setup/data1.cab` is read when the loose files are not there. A file present with other bytes (a patch, a mod,
   Trespasser CE's own files) is never taken.
4. Anything missing stops before a file is copied: **The installation is incomplete**, with the files named on the Play page
   and in the log. **Add the Disc's Folder...** then picks a second folder, read after the first: the original disc copied to a
   folder completes an installation that keeps its levels on the CD, was patched or has a modified executable. No ISO is needed.
5. Then the steps of a disc import: free space, staging, digests, check, activation, rollback. A version already installed
   copies nothing; the version folder itself, its `.install-temp` and `.install-backup` folders (which an install empties
   before it copies), or a folder that holds one of them, is refused as a source.

Every executable in the folders is named in the log by what it is: the retail `tpassp6.exe` of a version (the guest image's
source), the Russian release's text source, the retail `tpassp5.exe` or `tpassk6.exe`, the official Patch 1.1 `trespass.exe`, or
an executable the port does not know (size and SHA-256). None is a substitute for the guest image: the port runs the retail
`tpassp6.exe` of the version and makes the 1.1 fixes itself.

| What the folder holds | Result |
|---|---|
| The disc copied as it is (`setup\`, `data\`, `Readme.txt`) | the version is installed |
| A retail installation with its levels on the disk and the retail `tpassp6.exe` (as `trespass.exe`) | the version is installed |
| An installation that keeps its levels on the CD, or one with the Patch 1.1 `trespass.exe` | incomplete: add the disc's folder |
| An installation patched to 1.1 (its level files changed) | incomplete: add the disc's folder for the retail level files |
| The disc with Trespasser CE copied over it | incomplete for the files CE replaced; the disc's folder completes it |
| Another game, or a Trespasser build no profile knows | refused, with the data files' fingerprints in the log |

**Remove version** (with confirmation) deletes the selected version's folder; for an installation made before versions
existed, only the files of its manifest are deleted from `game\`. Disc images, saves, settings and other versions are
never touched.

**Older installations.** A `trespass.exe` left in `game\` or `game\versions\<id>` by an earlier launcher is ignored
(not listed, not deleted, not copied): import the version again to install its `guest.img`. Importing a version that is
already installed finds it and copies nothing.

## Settings

`user\trespasser.ini`, `key = value`; lines a writer does not own (comments, other keys) are kept, and the file is
replaced in one step. Booleans are written `1`/`0` and read as `1`/`on`/`yes`/`true` and `0`/`off`/`no`/`false`. A
missing or invalid value is the default, in the launcher and the game alike. The command line overrides a setting
for one run (`--renderer`, `--render-resolution`, `--aspect-ratio`, `--texture-filter`, `--msaa`, `--vsync`,
`--display-mode`, `--monitor`, `--window-size`, `--presentation`, `--show-fps`, `--skip-intro`, `--fps-limit`,
`--world-detail`). For controlled comparisons `--performance-optimizations`, `--threaded-rendering`, `--frame-queue`,
`--low-latency`, `--shader-cache` and `--bindless-textures` override the performance optimizations for one run;
they are never read from or written to the file.

| Key | Values | Default |
|---|---|---|
| `show_launcher` | 1, 0 | 1 |
| `display_mode` | `windowed`, `borderless` | `windowed` (F11 saves it) |
| `monitor` | 1-based, primary first | 1 |
| `window_size` | `WxH`; the launcher offers 720, 900, 1080, 1440 and 2160 lines at the aspect ratio | `1920x1080` (an earlier launcher's `auto` reads as it) |
| `presentation` | `letterbox`, `stretch` | `letterbox` |
| `renderer` | Windows: `d3d11`, `vulkan`, `software`; Linux: `auto`, `vulkan`, `software` | Windows `d3d11`; Linux `auto` (Vulkan) |
| `graphics_card` | the card's name as the launcher lists it | empty: the first usable card |
| `render_resolution` | `original`, `720p`, `1080p`, `1440p`, `4k`, `native`, `WxH` | `native` |
| `aspect_ratio` | `4:3`, `16:9`, `16:10`, `21:9`, `32:9` | `16:9` |
| `texture_filter` | `original`, `nearest`, `bilinear`, `anisotropic4`, `anisotropic8`, `anisotropic16` | `anisotropic16` |
| `msaa` | 0, 2, 4, 8 | 4 |
| `ambient_occlusion` | `off`, `low`, `medium`, `high`, `ultra` | `medium` |
| `fog_enabled` | 1, 0 | 1 |
| `shadows_enabled` | 1, 0 | 1 |
| `water_refraction` | 1, 0 | 1 |
| `enhanced_sky` | 1, 0 | 1 |
| `world_detail` | `standard`, `high`, `maximum` | `standard` |
| `dual_stow` | 1, 0 | 1 |
| `active_ai` | `original`, `enhanced` | `enhanced` |
| `official_patch_117` | 1, 0 | 1 |
| `quick_save_key`, `quick_load_key` | `F6`, `F7`, `F8`, `F9`, `Insert`, `Delete`, `Home`, `End`, `PageUp`, `PageDown` | `F7`, `F8` |
| `vsync` | 1, 0 | 1 |
| `fps_limit` | `unlimited`, `30`, `60`, `90`, `120`, `144`, `165`, `240`, `monitor` | `unlimited` |
| `show_fps` | 1, 0 | 1 |
| `show_frame_counter` | 1, 0 | 0 |
| `show_resolution_title` | 1, 0 | 0 |
| `skip_intro` | 1, 0 | 0 |
| `video_subtitles` | 1, 0 | 1 |
| `cheat_movement_speed` | 0.5, 1, 1.5, 2, 3, 5, 7.5, 10 | 1 |
| `cheat_jump_height` | 0.5, 1, 1.5, 2, 3, 5 | 1 |
| `cheat_invulnerability`, `cheat_infinite_ammo`, `cheat_freeze_dinosaurs`, `cheat_super_health`, `cheat_noclip`, `cheat_stealth`, `cheat_free_camera` | 1, 0 | 0 |
| `language`, `language_<version id>` | `en`, `pt-BR`, `fr`, `de`, `es`, `ru`, `it` | the language of the game version |
| `launcher_x`, `_y`, `_width`, `_height`, `_maximized`, `_fullscreen` | the launcher window | |
| `settings_version` | 4 | written with every change |

**Migration.** The first, experimental launcher (test 018) wrote no `settings_version`, and its file cannot tell a
chosen value from one written while trying the page out. A file without `settings_version` therefore has its display
and graphics keys (`display_mode` to `show_fps` above, `graphics_card` aside) removed once, at the next start, so the current defaults apply;
`show_launcher` and the launcher placement are kept, and the log says `came from the experimental launcher`.

Version 2 files were written by the launcher whose graphics defaults were Original filtering, MSAA off and VSync
off (log 023). Once, at the next start, exactly those values are removed (`texture_filter = original`, `msaa = 0` or
`1`, `vsync = 0`), so Anisotropic 16x, 4x MSAA and VSync On apply; every other value, and any other choice of those
three keys, is kept, and the log says `held the earlier launcher's graphics defaults`. Files written since carry
version 3 and are never reset, so choosing Original, Off or Off again sticks.

Version 3 files may hold the separate performance keys (`threaded_rendering`, `frame_queue`, `low_latency`,
`async_resources`, `shader_cache`, `bindless_textures`) and `max_object_detail`. Once, at the next start, the
performance keys are removed (the game chooses them itself), `max_object_detail = 1` becomes
`world_detail = maximum` unless the file already chose a World Detail, and on Windows `renderer = auto` becomes
`d3d11`. A file holding none of them is left as it is. Whatever a file says, those performance keys are never read
from it again, so an old value cannot turn a removed or automatic feature back on; the log says `the separate
performance settings were removed once`.

`recomp-registry.txt` stays the game's own registry; the Controls page edits its `InvertMouse` value, which the game's
options menu also changes. The launcher does not touch the game's other options. The run log's `[settings]` lines show what a run uses.

## Language

**Gameplay > Language** is the one language setting. Each installed game version keeps its own choice under
`language_<version id>` (`language_ptbr-117 = en`); a version with no choice yet plays in the language of its release
(English, Russian, Spanish or Brazilian Portuguese), and choosing English is stored like any other choice. The key
`language` of earlier builds still counts for English 1.0.116 and for `--language`, and never changes another version's
default. The release's own text (Russian strings and font, the Spanish and Brazilian Portuguese string tables) is kept;
the port's translation only fills what the release lacks. Languages are built into the port: there is nothing to
download, install or choose a folder for. Every language has the game's text, the words on its menu pictures, subtitles
and the port's own panels; voices, effects, music and videos always stay the English game files.

| `language` | Game text, menus and subtitles | Launcher |
|---|---|---|
| `en` | English | English |
| `pt-BR` | Brazilian Portuguese | Brazilian Portuguese |
| `fr` | French | English |
| `de` | German | English |
| `es` | Spanish | English |
| `ru` | Russian | English |
| `it` | Italian | English |

The combo lists English, Brazilian Portuguese, French, German, Spanish, Russian and Italian; with the launcher in
Brazilian Portuguese the same labels read Inglês, Português Brasil, Francês, Alemão, Espanhol, Russo and Italiano.

A game version released in the chosen language keeps its own menu pictures and text: only the Brazilian Credits button
(lettered Area de Trabalho in the release) is corrected. Another language relabels the pictures with the port's labels.
The game's own Show Subtitles option (Options > Audio) turns the captions on and off in every version; the Russian,
Spanish and Brazilian Portuguese releases hide the row, so the port draws it (Subtitles, Субтитры, Subtítulos,
Legendas). The option is On until a choice is stored, an Off chosen afterwards stays, and the choice belongs to each
version's own settings. The Spanish and Brazilian Portuguese Stream.tpa carry no caption text at all: the port gives them the captions
(and marks each sample's descriptor as having a block, as the game requires), translated into the language chosen.

**The launcher in Português Brasil.** Only Português Brasil translates the launcher; every other language leaves it in
English. The launcher follows the setting every frame, so choosing Português Brasil changes the whole launcher at once
(no Save, no restart) and choosing another language brings English back. The texts are the rows of
`launcher/localization/pt_br_ui_text.cpp` (English text to Português Brasil, the same scheme as the other ports); a text
without a row stays English, and messages built at run time are translated by known phrase. Logs, diagnostics and the
settings file stay English. The test `launcher_tests` fails when a text the pages show has no row.

**Settings of earlier builds.** `game_text_language` and `subtitle_language` became `language`: at the next start a file
with only the old keys gets the language they gave (a game text language wins, else the subtitle language), the old keys
are removed, and a `language` already there is kept. Files with the old keys still load.

The translated text lives in `assets/translations` (UTF-8) and is compiled into the executable:
`<language>.strings.txt` and `<language>.subtitles.txt` are the releases' text, made by `tools/translation_pack.cpp`
from the extracted TresCom downloads (not part of the build); `<language>.strings.port.txt` and
`<language>.subtitles.port.txt` complete them and are read only for what a release lacks (and for the key names the
Russian strings left in English); `<language>.interface.txt` holds the words of the menu pictures and the port's own
text, with `en.interface.txt` as the list of keys every language must have. GameStrings keep their IDs, string 10 (the
saves' file name) is never translated, and captions keep their own timings (0.2 s units; the port's captions use those of
the English sample). The only files written at run time are a translated copy of each menu `.ddf` the game opens, in
`user_data\cache\menu-text\<language>`, rebuilt at every start; deleting them changes nothing.

## Resolutions

The game window is created hidden at `window_size`, fitted with its borders into the usable area of the Monitor
setting's display, switched to the Display mode and only then shown. The game's own display modes and window requests
never resize it: a size you give it stays through videos, loading, gameplay and menus, and F11 returns to it.

Five sizes are kept apart:

| | What | Example (16:9, 1440p on a 1080p desktop) |
|---|---|---|
| gameplay | the game's own screen in gameplay: its DirectDraw mode, back buffer, z-buffer, viewport, camera and text | 2560x1440 |
| 3D render target | the Direct3D 11 colour, MSAA and depth targets | 2560x1440 |
| UI virtual canvas | menus and the in-game videos, as the game draws them | 640x480 |
| presentation | the swap chain shown in the window, letterboxed or stretched; the title bar names it | 2560x1440 |
| window | the client area | Window size |

With Direct3D 11 the game plays at the render size itself: its DirectDraw mode is the render box, so its viewport,
`D3DTLVERTEX` coordinates, clip extents, camera and text are all in those pixels and the target is drawn 1:1. Larger
boxes than 3840x2160 pixels in all (21:9 and 32:9 at 4K, 4:3 at 4K) play at the largest mode of their shape within that
budget, a multiple of 8 each way, and D3D11 still rasterises at the box. The retail engine has no limit below that
(32-bit addressing, 16.16 span coordinates good to 32767 pixels, viewport from the surface); the budget keeps the
host's per-mode buffers (front and back RGB565, 32-bit z, the renderer's reference and overlay copies: 14 bytes a
pixel, 111 MB at 3840x2160) small in this 2 GB process. The game's mode table (`0x006D0B48`, 60 sizes) and its video
options list (`0x0066DCA0`, 20 sizes up to 800 wide) are unchecked arrays: the host lists 12 modes at most.

The software renderer has its own limit: it keeps the Aspect Ratio's compatibility mode (4:3 800x600, 16:9 1024x576,
16:10 960x600, 21:9 1280x540, 32:9 2048x576), because the CPU rasterises every pixel. The registry's `Width`/`Height`
answer the mode of the renderer chosen at start, which stays until the game closes. Original keeps the
compatibility mode too, with the earlier automatic target (the smallest 4:3 size covering the presentation area).

**Render resolution.** A preset names a 16:9 size; with the Aspect Ratio (Display page) it gives the render box: wider
shapes keep the preset's height, narrower ones its width, and 21:9 takes the ultrawide monitor sizes. Native fits the
Monitor setting's monitor. 640x480 menus and videos get the largest 4:3 size inside it. The Aspect Ratio never changes by itself: 16:9 is the default modern shape, 4:3 (original) stays available, and a saved choice is never replaced.

| Preset | 4:3 | 16:9 | 16:10 | 21:9 | 32:9 |
|---|---|---|---|---|---|
| 720p | 1280x960 | 1280x720 | 1280x800 | 1720x720 | 2560x720 |
| 1080p | 1920x1440 | 1920x1080 | 1920x1200 | 2560x1080 | 3840x1080 |
| 1440p | 2560x1920 | 2560x1440 | 2560x1600 | 3440x1440 | 5120x1440 |
| 4K | 3840x2880 | 3840x2160 | 3840x2400 | 5120x2160 | 7680x2160 |
| Native, 1920x1080 monitor | 1440x1080 | 1920x1080 | 1728x1080 | 1920x810 | 1920x540 |

The run log names each size: `[settings] render resolution 1440p, aspect ratio 16:9: gameplay resolution 2560x1440
..., 3D render target 2560x1440`, `software renderer gameplay resolution 1024x576`, `UI virtual canvas 640x480 for menus
and videos (source 640x480), shown 4:3 at 1920x1440; presentation 2560x1440`, then per display
`[window] game screen WxH; presentation WxH in a WxH client` and `[d3d11] 3D render target WxH ... for the game's WxH
screen`. A window smaller than the render size shows it reduced; the game still renders at the render size.

**Menus and videos** keep the game's 640x480 canvas: their 4:3 picture is shown centred in the frame with its shape
kept (pillarboxed in 16:9 and wider), with the cursor mapped to that rectangle. Smacker videos are 640x480 assets and
are shown the same way; nothing is added to their pixels. Neither changes the resolution in the title.

**In-game menus and dialogs** (Esc menu, Options, Audio, Video, Controls, Save, Load, Restart, Quit, confirmations)
are drawn by the game for 640x480 and are 320x200 panels centred in the screen (`0x00411EA0`). Over a larger game
screen with D3D11 they are drawn into an offscreen 640x480 raster of the game's own DIB raster class (`0x0040FD80`)
and the renderer scales that canvas, in the same pass that presents the frame: the frozen gameplay picture stays on
the game's screen at its own resolution, the canvas is centred as the largest 4:3 rectangle (scale not rounded: 3x at
2560x1440, 2.25x at 1920x1080, 4.5x at 3840x2160, 3x at 3440x1440 and 5120x1440 with wider side bars) and its
unwritten texels are transparent. The hooks are the UI frame (`0x00417300`, which draws the windows and the cursor and
presents), the window and cursor draws (`0x00417380`, `0x00417410`, given the canvas as their raster), the frozen
picture's background (`0x0040C780`, given the screen back) and the centring (`0x00411EA0`, which sees a 640x480
screen). The canvas is sampled with the frontend's linear filter. The game reads the cursor raw (`GetCursorPos`), so
in menus and dialogs the host answers canvas coordinates (and the same in mouse messages): the frame pixel under the
cursor, taken at its centre, over the canvas rectangle, so every click lands on the control it is drawn over. The
menu text is GDI drawn into private DIBs by the controls (font sizes fixed in pixels), so it scales once, with the
canvas; the gameplay text policy above does not touch it. Windows are composed in the render frame and the whole frame
is shown reduced in a smaller window, so the window size never changes the canvas. The loading windows draw
themselves straight to the screen and stay as they were, and the software renderer keeps the original sizes.

**Gameplay text** (hints, tutorial, subtitles) is the game's own GDI text over the 3D picture. The game sizes its Arial
font from the screen width, `clamp(width / 20, 12, 32)` (`0x00468A80`, font class `0x0050E750`), so at 2560 wide it
would stay 32 pixels. The host keeps the share of the height it has at 800x600: on screens taller than 600 lines the
font is `height * lines / 600` (77 pixels at 1440), and the game's own layout (wrap width, line spacing, centring) uses
the font's measured widths, so it follows. The font is drawn aliased, as on the systems of the time, so drawing it reads
nothing under it: the text's `GetDC` starts a capture instead of a GPU readback, which at 2560x1440 would move 7 MB each
time a hint is drawn. Text stays at the game's anchors (top-left, centre or right of the whole screen); a centred
16:9 safe area for ultrawide is not part of this work.

Composited CPU pixels (text, software polygons) are drawn over the GPU target point-sampled; on the 64-bit host those of a
software polygon are drawn only where nothing in the scene is nearer. Each upload covers the
changed box and one transparent texel around it: at a non-integer scale (Original, or a mode inside a larger box) the
box's first target row can fall exactly on a texel edge, and the texel above the box used to keep an older picture,
which showed as a horizontal line through the tops of the text.

## True widescreen (Hor+)

Gameplay runs at a mode of the Aspect Ratio's shape (see Resolutions). Found in the retail binary:

- `0x00412A00` reads the registry `Width`/`Height` and snaps them to the mode table (`0x006D0B48`) filled by
  `0x00502970`, whose byte argument lifts an 800-pixel width cap in its callback `0x00502A60`; a size missing from the
  table falls back to 640x480 (`0x00502B40`). The host passes 1 (thunk wrapper, every aspect ratio, 4:3 included),
  lists both renderers' gameplay modes in its DirectDraw (12 modes at most) and answers `Width`/`Height` with the
  current renderer's mode, so the in-game video options (which list only modes up to 800 wide) cannot change it.
- `CCamera::SetProperties` (`0x0051FD90`) builds the projection from `tan(half horizontal angle)` (props `+0x48`,
  75 degrees by default) and an aspect (`+0x4C`) that CRasterWin derives assuming a 4:3 monitor: a widescreen viewport
  alone gives a stretched 4:3 frustum. The same call builds the camera-to-screen transform, the clip volume used for
  culling and the pixels-per-unit LOD scale.
- The host wraps it for the main camera (`[[0x0073F444]+0x14]`, perspective only): the call gets
  `tan * (W/H)/(4/3)` and the true `W/H`, so the vertical extent is the 4:3 one and the horizontal one grows; the
  caller's values are stored back, because callers copy, edit and set the properties again and savegames keep the
  angle. The LOD scale stays the 4:3 one. 75 degrees becomes about 91 at 16:9, 107 at 21:9 and 128 at 32:9.

**Field of view** (key `fov`, 60-110, default 75). Trespasser CE's `FOV` in `[Render]`: "how it would appear on a 4:3
display", the full horizontal angle of the 4:3 view, widened for wider displays unless its `LockHorizFOV` is set. In
CE it is read once (`0.0` or absent: the game's own angle; else clamped to 30-175) and applied when the main camera is
created, as the ratio of the new angle to the camera's own. Retail has no setting: `CCamera::SProperties` (`0x0051F720`)
sets 75 degrees through `SetAngleOfView` (`0x0051F890`, `+0x48 = tan(angle / 2)`, angles in 2^32 units per turn),
and a level's `CSetRendererAction` (`0x0046EFF0`) can set another angle. The wrapper above scales the angle the game
asks for by `fov / 75` before the Hor+ widening, so 75 is the retail camera bit for bit and a level's own angle keeps
its ratio. The range stops at 60 (the 4:3 vertical view 47 degrees) and 110 (4:3 vertical 94 degrees, 125 degrees
across at 16:9, 151 at 32:9): wide enough for modern screens while the projection stays well short of 180 degrees
(the angle is also capped at 170). There is no Vert-: every aspect ratio keeps the 4:3 vertical view of the chosen
field of view. The host sets it by calling `SetProperties` on the main camera again with its own stored properties
from the game's UI loop, which changes only its projection (never its position, rotation, speed or the save).

This happens before anything is projected, so the D3D TLVERTEX path, the software rasteriser and culling all see the
same wider view; nothing is stretched afterwards. Presentation Stretch only decides how the final picture fits the
window.

**Menus and HUD.** Menus are 640x480 and stay 4:3 (see Resolutions). In gameplay, the game lays out its text (hints,
subtitles) relative to the 3D viewport with left, centre and right anchors (`0x0050E8C0`); its font follows the
screen height (Resolutions, Gameplay text), so text stays undistorted and on screen. A dedicated ultrawide HUD layout
is not part of this work.

## Graphics

- **Renderer**: Direct3D 11 (default) or Software, for the whole run (there is no switch while playing).
- **Graphics card** (key `graphics_card`, the name as listed): every adapter Direct3D 11 can create the game's
  device on, in DXGI order (software adapters are left out). Two cards with the same name are both listed; the second is
  shown and saved as `Name (2)`, the third `Name (3)`, and names that are unique get no suffix. A setting with a
  plain duplicated name chooses the first of them. The game creates its device on the chosen card (its DXGI
  adapter index, kept when an unusable adapter sits before it). A missing setting, or a card that is no longer installed, uses the first card in the list, never a vendor
  preference; the launcher saves that card, and the log says `saved graphics card "..." not available; using ...`.
  The `[d3d11]` lines `graphics card: ... (DXGI adapter N)` and `device created: ..., adapter "..."` show the choice and the device.
  Software uses it too: its picture and the videos are shown through the same device. Anti-aliasing lists the
  chosen card's levels. Without a usable card the page says No graphics card found and Direct3D picks the device.
- **Field of view**: a slider (60-110 degrees across the 4:3 view) with its value and Default (75); see True widescreen.
- **Texture filtering**: Original (the filters the game asks for, its single texture level), Nearest (Unfiltered)
  (every texture point-sampled, sharp and pixelated: no bilinear, trilinear or anisotropic filtering; generated
  mipmaps are kept and the nearest level is picked without blending between levels, so distant textures do not
  shimmer), Bilinear (every texture, filtered between generated mipmaps too), Anisotropic 4x/8x/16x (where the game
  filters, with generated mipmaps; its point-sampled draws stay point). The renderer falls back 16x, 8x, 4x, 2x where
  a card has less and logs it once. Direct3D 11 and Vulkan (Windows and Linux) behave the same. Only the 3D world's
  textures change: menus, text, videos, water refraction, the sky, ambient occlusion and the other graphics settings
  are not affected. The Software renderer draws the game's textures itself, so the row is greyed out there.
- **Anti-aliasing**: Off, 2x, 4x, 8x MSAA. The launcher lists only the levels the graphics card supports for the
  game's colour and depth formats (asked of a short-lived device); a saved level that is not supported is pointed
  out, the game falls back 8x, 4x, 2x, off and logs it once, and a multisampled target that cannot be created is
  created without MSAA instead of failing.
- **Ambient occlusion**: Off, Low, Medium, High, Ultra (key `ambient_occlusion`, Medium by default; `--ambient-occlusion`
  for one run). Intel ASSAO over the D3D11 3D scene only: Low, Medium, High and Ultra are ASSAO's quality levels 0-3
  (Ultra is its adaptive level). It needs feature level 11.0; without it, or if the effect cannot be created, it stays
  Off and the log says why.
- **Fog** (key `fog_enabled`, On by default; every renderer, Windows and Linux). On is the game's own fog, untouched:
  `CFog::SetProperties` (0x00521500) builds its two tables (1024 steps of the distance as a share of the far clip, 8 bands)
  from the level's `SET_FOG` (`FogHalf`, `FogPower`, colour). Direct3D takes the terrain table per vertex into the specular
  alpha (1 + 0.5/6.5 - level/6.5, 255 unfogged, 0 the fog colour) and `D3DRENDERSTATE_FOGCOLOR`; the software polygons take
  the objects' table as a CLUT band. Off clears both tables and the terrain's fog start after the game builds them
  (`scene_options.c`, every frame, only when they hold fog): objects, terrain, water, impostors and CPU-drawn meshes are
  drawn unfogged in every renderer. The far clip, culling, LOD, geometry, sorting, physics and the level's fog properties
  (also in saves) are not changed. The sky keeps its own haze (it does not read these tables) and the frame is still cleared
  to the level's fog colour, so the far clip's edge shows against it. Read at start.
- **Shadows** (key `shadows_enabled`, On by default; every renderer, Windows and Linux). The original shadows are drawn into
  the terrain's own textures by 0x0052F210: static objects once (from 0x00493C30), moving objects and dinosaurs every frame
  through the moving-shadow pool, near the camera only (the level's `TrrNoShadowDist` times the quality's scale) and only
  where `qdQualitySettings[quality].bShadows` is set. Off clears that flag in the five quality rows, which is how the retail
  game's two lowest qualities have no shadows; nothing else reads it. Ambient occlusion is independent. The game draws no
  shadows on objects (its object shadow buffer is never filled) and none for Anne. Read at start. With Direct3D
  a shadow is never lighter than 0.63 of the lit ground, its value at the game's default brightness (`Gamma` 5 of 0 to 9); the game
  alone lightens it with the slider (0.88 at 7). `terrain_shadows.c` keeps row 0 of the terrain's colour ramp for it, the ground's own
  light using rows 1 to 31, and gives that row to ShadowLighting, for static objects, plants with see-through textures and moving
  ones alike. The game's table ends in zeros, so 8 and 9 light everything alike; the game reads those two as 7 (`registry.c`,
  `linux_advapi32.c`; the stored value is kept). An object casts one unless its level says `Shadow` = False or it is beyond its
  `ShadowCulling` (30 or 40 m for most plants).
- **Water refraction** (key `water_refraction`, On by default; Direct3D 11 and Vulkan, greyed out with Software and kept; on Linux
  it needs the Vulkan renderer, docs/LINUX.md):
  after Trespasser CE's refractive water. The game writes CEntityWater's rows (`water_rows`, 0x0060E3F0, from
  `FillWaterTexture`, 0x0060E590) into the system-memory source surface of its water raster (the pointer
  `CRasterD3D::Lock` got), then `CRasterD3D` vtbl+0x1C (0x00510240) copies that surface into the Direct3D texture the
  draws bind with `IDirect3DTexture::Load`. The host keeps, by texel address, the wave height's differences to the next
  column and row of every texel a row writes (exact floats; CE keeps them as bytes, trunc(x * 127.5 + 127.5)), and a
  Load whose source holds such texels links the texture it fills to that source: that texture is the water, whatever
  else it looks like. A draw of it with alpha blending gets its own shader: the scene behind is sampled at the pixel's
  own screen position (`SV_Position`) shifted by those differences, 0.35 of the target height per unit, faded as CE fades it by 1 / max(distance, 1 m). A vertex's
  rhw is 0.1 / its distance in metres (`CCamera::fInvZAdjust`), so the fade is saturate(10 x rhw): Beach water 6 to 33 m
  away fades to 0.155 to 0.03 of the full shift. The shader returns lerp(shifted scene, water colour, water alpha)
  with alpha 1, so the game's SRCALPHA / INVSRCALPHA blend keeps it as is (no second blend), as CE's own water shader
  (the shifted position is kept inside the game's 3D viewport, at texel centres: the shift is shortened along its own
  direction at the picture's edge, so the black outside the viewport is never sampled, filtered or smeared)
  does: still water draws exactly what Off draws, the refracted scene's share is 1 - alpha (the retail water palette's
  alpha runs from 0.25 to 1.0 with the light, 0x006F24E8 filled by 0x0051DBD0), and the water's colour, fog and alpha
  are the original's. The scene is copied once a frame before the first water batch (`CopyResource`, or
  `ResolveSubresource` with MSAA): one copy and one shader per frame, GPU only. Off, and any texture that is not linked,
  take the original path untouched. If its resources cannot be created, refraction is off for the session and the log
  says so once. The log says `water refraction: the 256x256 water texture is loaded from the surface its wave rows
  write` when the link is first made, `first water batch` with the texture's and vertices' alpha, the texture blend and
  the batch's distances and fade at the first refracted draw, and at exit the water batches, scene copies, the largest
  wave difference and the shift in pixels of the water's pixels (average, p95, p99, largest, with the wave and distance
  of the largest), sampled per triangle and weighted by area. With Software, the launcher greys it out ("Available with the Direct3D 11
  renderer") and keeps its value.
- **Enhanced sky** (key `enhanced_sky`, On by default; Direct3D 11 and Vulkan): the retail hardware sky (`CSkyRender::DrawD3D`,
  0x005242C0) is one textured plane fogged per vertex by depth, so its horizon haze ignores the level's sky fog band.
  CE's enhanced sky fogs by view direction instead: with v the horizontal length of the unit view direction (0 straight
  up, 1 at the horizon), none up to the band's low edge (CSkyRender +0x30), all of it from the high edge (+0x2C),
  linear between; equal or inverted edges give a step and never a division, and unusable values (NaN, infinite, far
  out of range) keep the retail sky. The port draws the same retail plane and texture and takes v per pixel from the
  plane point the texture coordinates give (u = x · 1e-4 + 1.5 + scroll, v = y · 1e-4 + scroll) against the camera.
  Object, terrain and water fog are unchanged, and so is this haze with Fog Off. (The retail hardware haze is at most half
  fog, 1 - 1.5 x distance / 50 km clamped to 0.5; the software sky uses the same band on 1 - |z|.)
- **World detail** (key `world_detail`: `standard`, `high`, `maximum`; Standard by default): how far the world keeps
  its real 3D models, so how much pop-in there is. Standard depends on who draws the game's meshes. With Direct3D 11 and
  Vulkan the graphics card draws them; on a Vulkan card without clip distances the processor prepares them and Standard
  is the behaviour of the earlier releases. Where the card draws them, Standard keeps objects 3D as far as High, with the same models, and draws them 1.5x as far as their level's
  culling; the terrain and the heaps stay as before. High draws every object 2.0x as far as its
  level's culling (Standard where the processor prepares the meshes 1.2x), keeps an object 3D until its bounding sphere spans 128 px instead of 256 px (a tree of
  4 m radius about 78 m instead of 39 m at 1440 lines), lets entities at rest follow the same rule, keeps every mesh at
  its most detailed level (`bDetailReduce` at `[[0x006D2224]]+0x33` cleared, as Trespasser CE's
  `ForceMaxObjectDetail`: no object switches to a lower model, whose cards differ in shape and shade), refines the terrain (TrrPixelTol 3 and TrrPixelTolFar 9 at 480 lines instead of
  4 and 12; the terrain's own textures out to 1000 m instead of 750 m) and keeps an object drawn 10% farther once it is
  drawn, so one at its cull distance does not flicker. Maximum draws 3.0x as far, keeps objects 3D until they span 48 px
  (about 208 m for that tree, where the 256 px impostor would be drawn at a fifth of its size), keeps every mesh at its
  most detailed level as High does and refines the terrain to 2 and 6. The scene and terrain heaps are reserved larger with High and Maximum (scene 120000 and
  160000 polygons, 1998: 20000). When a scene reaches 85% of its polygon or vertex capacity, Maximum is lowered to High
  for the rest of that level and the log says why; nothing is left out silently. The level's far clip is never
  extended. Software keeps the 1998 distances at every level.
- **VSync**: On keeps the game's own Flip request (waits for the refresh); Off never waits.
- **Frame rate limit** (key `fps_limit`: `unlimited`, `30`, `60`, `90`, `120`, `144`, `165`, `240`, `monitor`;
  Unlimited by default): the start of each frame is held to a deadline on a high-resolution timer, after the frame is
  presented and before the game samples input. Match monitor follows the refresh rate of the monitor showing the game.
  With VSync on, a limit at or above the refresh rate adds nothing. The game measures its own frame time, so the limit
  changes how often frames start, never the game's speed.
- **Performance optimizations** are always on and have no row: `src/common/jpt_perf_policy.c` chooses the renderer's faster
  paths for the renderer and hardware (none with Software). A `performance_optimizations` line that an earlier launcher
  saved has no effect; `--performance-optimizations off` turns them off for one run, to look into a problem. They are a render
  thread (Direct3D 11 only when the driver records command lists itself; the runtime's emulation would be slower than
  drawing directly), a frame queue of one, the Direct3D 11 shader cache and the Vulkan pipeline cache
  (`user_data\cache`, checked against the card, driver, shader set and port version, rebuilt when foreign or damaged),
  parallel shader compilation and Vulkan pipeline prewarming on worker threads, and Vulkan bindless textures when the
  device supports descriptor indexing (otherwise the conventional descriptors draw). Low latency mode is not part of it (its wait before each frame lowers
  the frame rate) and stays a command-line choice. The picture is the same either way, and visual quality never
  depends on it. The log's `[settings]` line names the requested and effective state of each part, and a part the
  hardware cannot use says why.
- **Frame rate in title** and **Render resolution in title** (Gameplay, as in the other ports; keys `show_fps`, On by
  default, and `show_resolution_title`, Off by default): the title is always `Jurassic Park: Trespasser Recompiled | x64 |
  D3D11` (the renderer's name), then ` | 2560x1920` and ` | FPS: 60.0` when they are on and known, in that order, never
  with a separator left over. The resolution is the render size with D3D11 (the Render resolution box), the gameplay
  mode with Software or Original, not the window or the desktop; menus and videos do not change it, and nothing is shown
  until it is known. FPS appears after the first measured rate.
- **Frame counter** (Gameplay, as in the other ports; key `show_frame_counter`, Off by default): `FPS: 60.0` in a small
  panel in the top right corner of the game, from the same measured rate as the title. F6 cycles off, the counter and
  the performance overlay (frame time, 1% and 0.1% lows, CPU, GPU, present wait, draws, uploads, readbacks, polygons
  and guest sections; docs\PERFORMANCE.md) for the session without writing the setting (it starts as the launcher
  left it).
- **Enable Minimap**, **Enable Compass** and **Enable Waypoints** (Gameplay; keys `minimap`, `compass` and `waypoints`, On by
  default; a file without the keys and Reset all settings give On): three independent switches. Minimap is the circular
  map (F5 and L3 + R3 flip it in game). Compass is the strip at the top of the screen with the cardinal directions; Off
  hides only the strip. Waypoints is the current objective's marker everywhere it appears: the 3D diamond and arrow, their
  distance, the route markers, the strip's marker and the minimap's marker; Off keeps the compass, the minimap, the
  creature and vehicle markers, objectives, F4 Show Objective and subtitles. Compass and Waypoints have no hotkey; they
  are read when the game starts, so a change in the launcher applies to that run.
- **Skip Intro** (Gameplay, as in Dragon's Crown Pro PC; key `skip_intro`, Off by default): the opening video before
  the main menu (`tpassintro.smk`) and the one after New Game (`newgame.smk`) are not shown. When the game is about to
  play one of them, its own `NoVideo` value reads 1 for that call only, so `CVideoWnd::Play` takes the game's own
  no-video branch and returns as after the video: the main menu, or the level load, follows. The credits, the ending
  and the Video Test still play. In a custom level's session the two openings are the package's own when it has them, the game's otherwise, and `NewGameMovie=0` of its
  `fm.ini` turns the one after New Game off, as in Trespasser CE. Read when the game starts, so a change in the launcher applies to that run.
- **Video subtitles** (Gameplay; key `video_subtitles`, On by default; a file without the key and Reset all settings
  give On): the spoken lines of `tpassintro.smk`, `newgame.smk` and `win.smk` in the game's language, drawn over the
  picture; `credits.smk` has no dialogue. Only the retail files (size and SHA-256 of their first 64 KiB) get them. Read
  when the game starts. Log: `[video-subtitles] enabled`, `tpassintro.smk timeline: 16 cues`.
- Draw distance, LOD, texture sizes, texture memory and generated mipmaps are not settings: they are part of the
  Direct3D 11 renderer (see the README and `[graphics]` in the log).

## Cheats

The page lists the cheats worth keeping from one session to the next, as Dragon's Crown Pro PC does: **Movement Speed**
and **Jump Height** (a select of the same values F10 steps through, 1.0x the original) and **Invulnerability**,
**Infinite Ammo**, **Freeze Dinosaurs**, **Super Health**, **Noclip**, **Stealth Mode** and **Fly / Free Camera** (Off or On,
Off by default). Nothing is on in a file
without the keys, and a value that is not one of the listed ones reads as the default. The page's help says: press F10
while playing to open the Cheats menu; what it changes applies only to the current session.

- **One list.** `src/common/jpt_cheats.c` holds every cheat once: label, help text, settings key, kind, default and
  choices. The page (`LauncherCheats()` in `launcher/options.cpp`), F10 (`debug_menu_policy.c`: its rows and labels) and
  the settings table read it; `cheats_tests` and `launcher_tests` fail when they stop agreeing.
- **Saved and session.** Save and PLAY write the keys like any other setting; Reset all settings puts them back to the
  defaults in the file too. At start the host reads them once (`cheats_start`, log line `[cheats] saved: Movement Speed
  1.0x, ...`) and F10 starts from those values. F10 never writes the file: it only records what it changed over the
  saved value (`jpt_cheat_session_t`), so a cheat cycled back follows the saved value again, and the next start uses
  the saved values.
- **F10 only.** Heal, Teleport and Level Select are actions, not settings.
- **Noclip and Fly / Free Camera per level.** Another level or the main menu puts both back to the saved value. Saved
  On, Fly / Free Camera waits until the level's camera follows Anne's head, then takes the controls from her; turned on
  from F10 when the camera does not follow her, it turns off again.
- **Removed from F10.** Show Coordinates and Third Person.

## Gameplay > Trespasser CE

A section of the Gameplay page: "Gameplay enhancements reimplemented natively from Trespasser CE." Nothing of Trespasser
CE is needed or read; the options are the port's own code over the retail game.

- **Dual stow** (key `dual_stow`, On by default): one item on the belt and one on the back while the hand stays free.
  Retail already has the two slots (CPlayer +0xE38 belt, +0xE3C back) and saves both; what it lacks is a way to end
  with both stowed and the hand empty. The port wraps the retail stow handler (0x004610D0) as CE does it:
  - holding **Rotate Arm** or **Rotate Wrist** (by default Ctrl or Shift; LB/RB on a gamepad) while pressing
    **Stow/Retrieve** stows the held item into the slot it fits and does not fetch the other slot's item;
  - with both slots full and the hand empty, Stow/Retrieve with Rotate Arm or Rotate Wrist held takes the back's
    item, without them the belt's;
  - everything else is retail (a full slot swaps with the held item, an item that fits nowhere is dropped);
  - CE's per-slot retrieve pose is kept on the host side, seeded from the save's.
  No save format change: a save with both slots full is an ordinary retail save. Off is the retail handler. Turning it
  Off with two items stowed loses nothing: the next Stow/Retrieve takes the belt's item, as retail would.

Quick Save and Quick Load are not options: they are always available, with their keys on the Controls page
(F7 / F8 by default; [CONTROLS](CONTROLS.md)).

- **Active AI** (key `active_ai`, `enhanced` by default; `original` or `enhanced`): how many creatures can be active
  (thinking, moving, with physics) at once. Original is the retail limit of 3 and installs nothing: the game runs its
  own code. Enhanced is 6, as Trespasser CE's `MaxActiveAi` (CE accepts up to 7; the port offers 6). Retail compiles
  the limit into the `CAISystem` code, so Enhanced replaces the 12 functions that use it (constructor and destructor,
  Activate, Deactivate, the radius release and the two radius queries, the think scheduler, Process, save, load, and the
  brain's influence loop through its tail call) with the same logic over 6 entries; entries 1 to 3 stay in the game's
  object and 4 to 6 live beside it. Activation keeps the retail rule (the nearest animal displaces the farthest one) and
  adds CE's physics guard: retail's physics holds 50 boxes (0x00699D40) and its allocator silently gives an object no
  physics when they run out, so an animal whose boxes do not fit (in use, less the one it replaces) stays inactive; the
  log says so once. Saves keep the retail layout: the active list is a fixed block of 10 handles, which already holds 6,
  so a save is byte-identical to retail's while 3 or fewer are active, and retail saves load unchanged. Read when the
  game starts: a change applies at the next start.

- **Patch 1.1 fixes** (key `official_patch_117`, On by default; Gameplay > Official Patch 1.1): DreamWorks
  Interactive's official v1.1 build 117 patch, studied against the retail build 116 and its levels; the patch is never
  needed or read. Every retail level scene (`be`, `jr`, `ij`, `it`, `lab`, `as`, `as2`, `sum`) carries a `Terrain`
  section that `CTerrain::pcLoad` (0x00475010) loads into `TrrPixelTol` (0x0066FAD8) and `TrrPixelTolFar`
  (0x0066FB68); build 117's scenes change them from 8 and 20 to 10 and 50 pixels in every level, the patch's "Adjusted
  terrain texture resolution". The game reads a scene with `LZOpenFileA`/`LZRead`/`LZSeek`; when the opened file is a
  retail level scene (name, size and SHA-256), the port reads it, writes the two official values only where the retail
  ones still are, and serves those bytes to that handle. Any other file, or a scene whose values differ, is read as it
  is (`[patch117] ... skipped`). Each load starts from the retail file, so the fixes apply once per load. Saved games
  keep the values they were saved with, as build 117 does with a 1.0 save, and stay retail saves (build 117 only raised
  the save version from 22 to 23 to look its levels up in its own `Patch` folder; the port keeps 22). Under Direct3D 11
  the port's terrain caps still apply on top (`terrain_quality.c`). Off reads every file unchanged. The log says
  `[patch117] official Patch 1.1 fixes: on` at start and `[patch117] applied 2 official level fixes to BE` when a level
  loads.

  The same setting carries the patch's "Occasional object disappearance" fix. When an object moves, the world database
  re-files it with `CPartition::bAddChild(object, test_priority = 1)` (0x00475F60, from the move path 0x00605AF0): a
  partition refuses an object of lower priority (bits 0-3 of +0x10) and otherwise offers it to its children first. Build
  116 asks the children with the test off, so a moved object could be filed under a child of higher priority, which the
  render traversal (0x00519B20, the shadow pass with it) skips with everything under it when the render quality
  is below that priority: the object and its shadow vanished. Build 117 passes the caller's flag down; the port's
  override of 0x00475F60 does the same when the setting is On and leaves every call as retail when Off. Loading and
  rebuilding the partitions pass the flag off in both builds and are unchanged.

  The other fixes run inside large lifted functions, through host hooks the lift places in front of single
  instructions (`src/host/lift_hook_list.h`, `tools/lift_hooks.py`); every hook does nothing when the setting is Off.

  - **Jump consistency.** Build 116 replaces the pelvis jump request (0x0067AFA0..A8) on every frame in the hand-off
    0x004F0960, so a press is lost when no 10 ms physics step of that frame finds ground. Build 117 keeps it: the key's
    hit frame and, while the key stays held, every frame with no request pending arm it, and Foot_IDOF (0x004E2470)
    drops it after 25 ground checks that could not jump (0.25 s). A held key therefore jumps again on landing. The
    game's own impulses (0x00456490, 0x004609F0) get the same lifetime.
  - **Object pickup, keypad interaction, centering aim** (build 117's hand rework). The raise moves into a function of
    its own (117 0x443320, reimplemented in `patch117_player.c` over 116 functions): an empty hand aims at the view box
    centre at 0.7 m (0.8 m in 116; the stow target too) and, for its first 0.4 s, a hand whose way is blocked by
    anything but the terrain or the player is tucked at the shoulder instead of being pushed into it; the hand settles
    by time or a clear way, not by reaching the box. The mouse steers it only once raised, a grab needs the new state 3
    (the hand once inside the view box; 116 grabbed at 2), and the view follows the hand only in state 3 (116 dragged it
    at once). A picked-up object is lifted 0.1 m at once and held 2 s (116: 1 s, with a 0.5 s strong arm at every raise
    that 117 dropped) before it is pulled in to carry. Raising the hand with a free gun no longer recentres it in the
    view, and looking past the head's 30 degree range turns the body by the whole angle. No keypad code exists in the
    executable: keypads are level triggers the finger touches, so the keypad fix is this hand (shorter reach, no
    pushing into panels).
  - **Interpenetration of compound objects, box-box.** In box-box 0x004E9780 a corner already deeper than the 0.09 m
    skin behind every face of a sub-box got no force; 117 pushes it out along the line from the sub-box core and kills
    the closing velocity. The velocity kill (0x004E85A0) now turns the face normal by the sub-box's own rotation. The
    edge-edge contact code is in build 116 but its gate (per-pair bytes +0xFB4) is never armed; 117 runs it once per
    pair, from the box with the larger smallest half extent (taken when the box is set up, 0x004EDFA0). In the broad
    phase (0x004DC600) pairs that ignore each other's collisions now wake each other. The rest of the box-box changes
    (coefficients hoisted out of the corner loop, cached pointers, the box pool relayout) give the same results and are
    not reproduced; the world-query changes follow 117's rebuilt terrain records and have no visible effect outside
    the terrain's edge, so they are not either.
  - **Floating objects.** The world files (`.grf`, read expanded through `LZRead`) of IJ and IT get the official
    placements of 177 static objects (IJ's billboard vegetation lowered 0.5 m, palms and shrubs in IJ and IT), and AS's
    scene the official resting place of one rifle, each written only over its retail bytes in a retail file (name,
    size, SHA-256). Left out, because build 117 placed them together with changes the port cannot reproduce:
    objects on or near re-encoded terrain (`.wtd`: every level except AS and AS2; all of BE's and JR's moves), objects
    whose new place leaves their 116 partition (build 117 rebuilt every partition: the AS2 truck and its crates, AS's
    ruins, most of IJ's billboards, IT's keypad lowered 0.15 m), everything resting on those, and the added and removed
    objects. A world file is read again on every load, saves included, so the placements follow the setting at once;
    the rifle's applies when AS starts from its level file. `[patch117] applied 172 official object placements to IJ`.

The launcher detects **ActDie and ActJump** from a custom world's animal properties. The package's explicit
`[Game] EnableAiActivityEx` takes precedence, with bit 13 for ActDie, bit 15 for ActJump, twelve more bits for
Trespasser CE's extended activities ([CUSTOM_LEVELS](CUSTOM_LEVELS.md)) and `0` to disable them all. There is no **Bump mapping**
option: the original bump maps are already drawn by the game's own bump spans into the Direct3D 11 frame, exactly as
retail.

Vanilla (closest to retail): Dual stow Off, Active AI Original, Water refraction Off, Enhanced sky Off, Maximum object
detail Off, Ambient occlusion Off. Quick Save / Quick Load and the bug fixes stay.

## Next targets (not in this work)

A dedicated ultrawide HUD, an uncapped frame rate and the x64 host (its own branch).

## Manual test

1. Start the game: the launcher opens on Play with "Ready to play · English · Build 116", the header art, the sidebar
   icons and Sponsor on GitHub left of Quit; compare it with Dragon's Crown Pro PC and 13 Sentinels side by side.
2. Graphics: Render resolution follows Display > Aspect ratio (16:9 1440p: 2560 × 1440; 21:9: 3440 × 1440).
3. 4:3, 16:9, 21:9, 32:9 in turn: more world to the sides, the same height, no stretching, text readable.
4. Render resolution 1440p, then 4K: the log's `3D render target WxH` lines show the real size.
5. F11, Esc, F1, F2 (controls card in a level), Alt+F4 as before (F12 does nothing; F5 toggles the minimap); F11's choice is kept for the next start.
