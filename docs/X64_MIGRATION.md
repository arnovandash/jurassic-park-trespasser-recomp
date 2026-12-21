# Native Windows AMD64 host

Status: **the Windows product from v0.1.7 on.** The maintainer played it during development with Direct3D 11 and Vulkan
on Windows; the items of section 5 that are still marked pending have not been confirmed in play.
`tools\build.ps1` builds the native 64-bit `trespasser_recomp.exe` by default; it runs all three lifts with no WoW64, no
native32 runtime and no x86 code. The 32-bit build (`-Arch x86`, native32), which the published releases up to v0.1.6
ship, stays buildable as the reference until parity is reached and is then removed.

Statements are marked **[verified]** (built or run, as named), **[static]** (read from code or headers, not executed)
or **[pending]**.

## 1. Architecture

The Windows AMD64 program is the 64-bit host the Linux port already uses, built for Windows: the same sources, the same
CMake file (`cmake/JptLinux.cmake`, entered from `CMakeLists.txt` when the pointer is 8 bytes), the same tests.

```
64-bit host process (clang-cl + lld-link, AMD64)
 |- guest window: one 4 GB reservation (src/host64/guest_memory.c); a guest address is an offset into it
 |    trespass.exe at its own base, MSVCIRT.DLL as a lifted module, guest heap, stacks, TIB
 |- the three lifts (lift116, lift_es117, lift_ptbr117) compiled as C for AMD64; SelfMod lifted (46 entries)
 |- imports and COM methods: 32-bit thunk addresses -> host functions (src/host64/guest_thunks.c, src/linux/*)
 |    the HLE of kernel32, user32, gdi32, msvcrt, advapi32, lz32, winmm, ddraw/d3d, dsound, smackw32, Processor.dll
 '- renderers: Vulkan (default) and Software; launcher: TRG Launcher in an SDL3 window
```

Invariants: guest pointers are 32 bits and host pointers never enter guest memory (`gp_store_ptr` refuses them,
`gm_scan_qwords` finds leaks); no guest byte is executed; no 32-bit DLL is loaded; no emulator.

Native x86 dependencies and what replaces them **[static; boot verified]**:

| x86 dependency | AMD64 host |
|---|---|
| native32 (pcrecomp runtime, guest = host addresses) | src/host64: guest window, call spine (`lx_call_guest`, import trampolines, machine lock, per-thread registers) |
| SelfMod native entries | lifted with its patch sites; `SelfMod lifted entries 46` in every boot |
| MSVCIRT.DLL | lifted module of lift116, mapped into the window |
| SMACKW32.DLL | host Smacker decoder (src/linux/linux_smack.c) over FFmpeg |
| Processor.dll | answered from the host's CPUID (src/linux/linux_processor.c) |
| DirectDraw/Direct3D/DirectSound COM | guest COM objects with thunk vtables over Vulkan/Software and SDL3 audio |
| Win32 ANSI paths | UTF-8 code page manifest (`src/compat/win64/host64.manifest`, Windows 10 1903+) |
| POSIX calls of the shared host | `src/compat/win64` (clock, sleep, environment, directories, pread, links, statvfs) |

## 2. Build

```powershell
.\tools\build.ps1                    # RelWithDebInfo, build\cmake\clangcl-x64\bin\trespasser_recomp.exe
.\tools\build.ps1 -Config Release    # ThinLTO for the host libraries, build\cmake\clangcl-x64-release
```

`-Run` is a switch: `-Run True` and `-Run $true` mean the same as `-Run`, `-Run False` builds without starting, and the
value is never passed to the program. The program is `build\cmake\clangcl-x64\bin\trespasser_recomp.exe` (`...-release\bin`
for Release), with the launcher images in `bin\assets\launcher`.

Startup: the program opens the `--log-file` it is given before it reads any other argument, so a refused command line or a
folder that cannot be prepared is written there (`[startup]` lines, then `mode`, program, game and user-data folders).
When no log can be opened at all, a dialog states the cause, because the AMD64 program has no console. A missing
runtime DLL is reported by the Windows loader before the program runs and cannot be logged.

Launcher **[static; parser tested]**: as with the x86 program, `--run` (what `-Run` passes) is accepted and the launcher
opens; Play starts the game in the same process, so there is no second launch. `--skip-launcher` is the direct start
(once, and not when the game files are not ready), `--launcher` forces the launcher. Settings and user data are the
same `user_data\launcher\trespasser.ini` and `saves\`.

Crash report **[verified: linux_crash_tests]**: the text report (exception, guest registers, last import, present and
audio stages, stack) goes to the log, and a minidump is written next to the log by the x86 program's writer
(`src/host/crash_dump.c`, `MiniDumpWriteDump` on a helper thread). The dump stays on the computer; nothing is uploaded.
On Windows the log tags of the 64-bit host's subsystems drop their `Linux ` prefix (`[DDRAW]`, `[presentation]`).

Display **[verified headless: presentation_tests, linux_display_tests, linux_ddraw_tests; not confirmed in play]**: both
64-bit builds plan the display with the x86 host's arithmetic (`jpt_display_plan`, `linux_display.c`). The gameplay
screen has the shape of the Aspect Ratio setting (4:3 800x600, 16:9 1024x576, 16:10 960x600, 21:9 1280x540, 32:9
2048x576), with the widescreen mode hook, the Hor+ camera, the registry `Width`/`Height` answer and a DirectDraw mode
list within the game's 20-entry options table. F11 swaps windowed and borderless and saves `display_mode`; Alt+Enter
does not toggle, as on x86. The 3D render target follows the Resolution setting at that shape
(`Native` takes the chosen monitor), and the AMD64 manifest declares per-monitor v2 DPI awareness. The window follows
dragons-crown-pro-pc: created hidden at Window size (default 1920x1080), fitted with its borders into the usable area of
the Monitor setting's display, switched to the Display mode and only then shown. The guest's display modes and window
requests never resize it. The title is the x86 host's (product, `x64`, renderer, and the
resolution and frame rate when those settings ask for them). Texture uploads use the x86 host's performance-counter
window instead of 15.6 ms tick steps.

Gameplay overlays **[verified: linux_present_tests, linux_gdi_tests; not confirmed in play]**: as on x86, the host's
panel (compass, minimap, objectives, prompts, F10 menu, FPS counter) and the game's text, taken from the text layer
(`text_layer.c`), are drawn at the presentation view's pixel size with the display's scale, independent of the guest
screen and the render box, and composited by Direct3D 11, Vulkan and Software. The x86 menu canvas (`ui_canvas.c`) and
gameplay text scaling (`game_text.c`) are shared. Window modes are SDL3's (`windowed`, desktop-sized `borderless`); the x86 window code is not part of the AMD64
program, and Direct3D 11 presents into the SDL3 window (item 4 below).

Gameplay text **[verified: linux_gdi_tests, linux_boot_tests]**: the in-game text font (objectives, messages) measures its
glyphs on `GetDC(NULL)`. That call returned no context, so the widths were stale stack values and the word wrap overran
its line table, which crashed in the text copy or draw (logs 579 and 580). The screen context is now answered, and
translated text gets the x86 host's unsigned-width layout (`src/linux/linux_game_text.c`).

Visual Studio's clang-cl and lld-link (the "C++ Clang tools for Windows" component) are required: the 64-bit host uses
GNU C extensions, so MSVC is refused. The lifted C compiles at `/clang:-O2` (Linux: `-O2 -fno-strict-aliasing`; `-GenOpt` changes it). The x86 build is
unaffected: its code is now under `JPT_NATIVE32` where it was under `_WIN32` and meant "native32".

The lifted objects keep the x87 values a function pushes in its own locals and hand them to the shared register ring at
every call, hook and return (`RECOMP_X87_LOCAL`, pcrecomp's opt-in, `cmake/JptLinux.cmake`). **[measured: the
`water_tests` harness and Unicorn on the exported cases, not in play]**: water rows and steps and the occlusion test
give byte-identical results 3 to 5 times faster; the polygon submit gains less, partly within the timing noise. The host kernel of the water
wave step is therefore not installed on the AMD64 program; the water rows kernel stays, because the GPU refraction reads
its texels.

Executable **[verified: dumpbin]**: machine x64, GUI subsystem, ASLR with high entropy, DEP, the UTF-8 manifest, only
64-bit system DLLs and the VC++ runtime. `SetDllDirectoryA("")` takes the current folder out of the DLL search, as in the
x86 program.

## 3. Tests

`tools\test.ps1` builds the AMD64 suites in `build\cmake\clangcl-x64` and runs them under "Windows AMD64 host"
(`x64_tests` and `win64:<suite>`), each with the gate's `TMPDIR`. Results of this change **[verified]**, Windows 11,
clang-cl 22.1.3, RelWithDebInfo, 4 jobs, no warnings (`/W4 /WX`):

| Suite | Checks | Notes |
|---|---|---|
| x64_tests | 351/0 | includes the guest-window edge fixes (`gm_contains`, `gp_string` at 0xFFFFFFFF) |
| trespasser_x64_probe | exit 0 | 297 imports bound, 44/44 SelfMod patch sites |
| linux_call_spine_tests, linux_guest_ptr_tests, linux_cs_tests | 22, 16, 2 / 0 | |
| linux_user32_tests, linux_gdi_tests, linux_ddraw_tests | 83, 75, 71 / 0 | |
| linux_crash_tests | 22/0 | a real access violation in a child process, reported and still fatal; with a log, a minidump (`MDMP`) next to it |
| linux_gdi_tests, linux_startup_tests | 82, 34 / 0 | `GetDC(NULL)` measures the gameplay text font; `--run` opens the launcher |
| update_tests, vulkan_policy_tests, bug_report_tests | 314, 519, 579 / 0 | no x86 package installed over AMD64; requested and drawing renderer both logged |
| linux_stream_tests, linux_d3d_tests, linux_hotkey_tests | 341, 501, 37 / 0 | |
| linux_hle_tests | 76/0 | UTF-8 Cyrillic install path with spaces |
| linux_save_files_tests, linux_level_abort_tests | 39, 21 / 0 | x86 `.jpg` save pictures still shown and deleted |
| linux_module_tests | 42/0 | |
| linux_boot_tests | 164/0 | real guest, headless: en-116 and ru-116 (lift116), es-117 (lift_es117), ptbr-117 (lift_ptbr117) map, bind and present; New Game reaches 213 of 297 imports |
| linux_session_tests | 12/0 | New Game, save, walk away, load, second game |
| linux_features_tests | 103/0 | New Game into the first level with every host feature on |
| linux_shutdown_tests | 79/0 | signals (SIGINT, SIGBREAK), window close, Alt+F4, guest thread joins |
| linux_video_tests | 19/0 | intro and New Game videos decoded through FFmpeg, with their subtitles |

Display and text layout update **[verified]**, Windows AMD64, 1-2 jobs, no warnings: `linux_display_tests` 51/0,
`presentation_tests` 2882/0 (x86 and AMD64), `linux_boot_tests` 244/0 (the game's own font constructor and word wrap
probed on en-116, ru-116, es-117 and ptbr-117, translated text on the last three), `linux_features_tests` 103/0,
`linux_session_tests` 12/0, `linux_shutdown_tests` 79/0. Ubuntu 20.04: the same suites pass, with
`linux_overrides_tests` 326/0.

Supported override lists: 83 entries for 1.0.116, 82 for es-117 and 80 for ptbr-117. The entries a 1.1 release lacks
are Patch 1.1 fixes its executable already contains (es-117: the jump hand-off; ptbr-117: the jump hand-off,
`CPartition::bAddChild` and the physics box set-up).

Parity update **[verified]** headless, Windows AMD64, 1 job, no warnings: `sync_tests` 48/0, `frame_metrics_tests`
69/0, `linux_shutdown_tests` 86/0, `linux_session_tests` 14/0, `linux_features_tests` 103/0, `linux_boot_tests` 245/0,
`smacker_ffmpeg_tests` 106/0, `linux_video_tests` 19/0.

- **Frame diagnostics**: on Windows `perf_section_begin` counts performance-counter ticks, which the frame counters read
  as nanoseconds, so frame times were 100 times too short (1622 frames "in 0.3 s"). `perf_section_ms` converts stamps
  on both platforms. The log's clock no longer restarts when the launcher quits SDL; game timing was not affected (the
  guest's `GetTickCount` and performance counter run on SDL's counter, and the restart happened before the game).
- **Menu sounds**: the menus read `<Installed Directory>\menu.tpa`, the saves drive here. The 64-bit host now serves the
  game's `data\Menu.tpa` for it, as x86 does, and lowers the selection sound to the x86 menu level. `linux_session_tests`
  mixes the DirectSound output after the New Game click (SDL's dummy driver, no device) and requires sound.
- **Exit code**: the menu Quit returned 1 ("setup failed" in `tools\build.ps1`) because the 64-bit host passed WinMain's
  return through unchanged. It now follows the x86 rules (`src/common/jpt_exit_policy.h`): 0 for the menu Quit and the
  window close, 6 when start-up did not complete, 7 for an error exit.
- **Imports line**: `resolved 271/297 (245 in the host, 26 through the lifted DLLs)`; it counted the host only (245/297).
- `[vulkan] threaded rendering: render thread running` replaces the misleading `none` (the thread was running).
- Focus changes: the game itself releases its Direct3D device and restores and sets its display mode on each
  `WM_ACTIVATEAPP` (the retail behaviour, x86 included); the host's Vulkan device is not recreated.
- The features suite's TELE check measures each refused command across its own Enter, with the 0.5 m tolerance.

Not run on Windows: `linux_paths_tests` (its fixtures are absolute Linux paths), and the other shared suites that are
not built for AMD64 yet (scripts, audio, gamepad, panel, frontend, launcher).

Timings of the headless suites (wall clock, one run each, not gameplay frame rates) **[verified]**: boot 15 s,
shutdown 52 s, session 110 s, features 122 s. No comparison with the x86 build was measured: the x86 host has no
headless boot, so no performance claim is made.

## 4. Memory

**[static]** The x86 program is a 2 GB process (not `/LARGEADDRESSAWARE`, `CMakeLists.txt`): the guest's image, heap
and stacks share those 2 GB with everything the host allocates (renderer and driver memory, SDL, decoded HD art,
textures, caches, audio).

In the AMD64 program the host allocates outside the guest window, from the 64-bit address space, so none of that counts
against the guest any more. The guest keeps these limits, on purpose:

| Limit | Value | Why it stays |
|---|---|---|
| Guest window | 4 GB reservation (`GM_SPAN`) plus a 64 KB tail guard | guest addresses are 32 bits |
| Guest allocations | first fit in 0x01000000-0x7F000000 (`GM_ANY_LO`/`GM_ANY_HI`), 2016 MB | the retail game was a 2 GB process; addresses above 2 GB would reach code that compares pointers as signed values, which nobody has audited across the lifts |
| Thunks | 0x7F000000-0x7FFF0000 | import and COM method addresses |
| `GlobalMemoryStatus` | at most 0x7FFF0000 (2 GB) | the game multiplies these values in 32 bits |

Raising the guest's 2 GB would need that audit (signed pointer comparisons in the lifted code) and is not part of this
change.

**[static: `linux_memory_tests`, `x64_tests`; not measured in play]** Once a second the host reads the RAM (Windows
`GlobalMemoryStatusEx`, Linux `MemAvailable`), its own resident and private memory, the guest window's reservations and
heap, and the renderer's video memory budget and use (Direct3D 11 `IDXGIAdapter3::QueryVideoMemoryInfo`, Vulkan
`VK_EXT_memory_budget`). The log gets a `[memory]` line at the first frame, at every change into or out of low memory,
and a session summary of the peaks at exit. A host cache budget is a sixteenth of the RAM, from 512 MB (8 GB of RAM) to
8 GB (128 GB). It falls to 512 MB while available RAM stays under a tenth of the total (2 GB at most), until one and a
half times that is free again. No cache of the AMD64 program is sized by it yet, and the guest's texture budget stays at
96 MB. The work line's texture cache counts the guest's surfaces; the renderer's own texture creations are counted
apart (`GPU textures created`).

**[static: `host_tests`, `linux_ddraw_tests`; not measured in play]** `JPT_TEXTURE_BUDGET_MB` (96, 128, 192, 256, 384
or 512) replaces the 96 MB budget for an A/B run. Every value divides without a wrap in the host's split (image cache
held at 20 MB) and the log says `JPT_TEXTURE_BUDGET_MB <n>: used`. The engine takes no more than the video memory
DirectDraw reports. `GetAvailableVidMem` used to answer a fixed 256 MB on the 64-bit host, so 384 and 512 behaved as
256. It now answers the renderer's video memory budget, as the x86 host answers the adapter's dedicated memory: at most
2 GB - 1, and 256 MB only while the renderer cannot report a budget. The log line `GetAvailableVidMem: <n> MB` shows
which answer the game got. The default budget stays at 96 MB.

## 4.1 Performance **[static; compiled only by syntax checks, not measured in play]**

- **Profiler**: `JPT_GUEST_PROFILE` = `off`, `light` (default) or `detailed`. The sampler reads the published state every
  5 ms. On Windows it also holds the guest thread for a moment, to read its stack: in Light only one tick in ten, fewer
  while holds run past 1 ms, and none after 16 failed reads or once shutdown begins. The log gives holds tried, read,
  failed and skipped, their average, longest and spread, the longest holds with their function, and the frames of 25 ms
  or more. For an A/B run, set the variable in the same PowerShell before `.\tools\build.ps1 -Run`
  (`$env:JPT_GUEST_PROFILE = 'off'`, then `'light'`, then `'detailed'`) and compare the frame lines.
- **Target captures**: a 32 px tile already holding the capture mark in the CPU copy or the reference is not filled
  again. A compare reads one array where the reference is marked. Large compares run in row bands on the resource
  workers. The flip line adds `Mpx already marked` and `compares in bands on the workers`.
- **Text**: glyphs are cached per scale and character (2048 slots, 4 MB arena). The text layer clears only last frame's
  boxes, claims and settles a row at a time, and keeps a version, so Direct3D 11, the CPU panel and the Vulkan UI upload
  the game's text again only when it changed.
- **Vulkan host overlay**: the HUD, the menus and the counter go to the GPU as Dear ImGui draw lists, as on x86 (`host
  overlay mode gpu` in the log; `JPT_VULKAN_CPU_OVERLAY=1` or a refused submission keeps the CPU layer). Host layers and
  the UI are placed by the view's rectangle in the window, not inside the renderer's picture rectangle. That rectangle
  had placed a letterboxed overlay twice over.

## 4.2 Performance phase 4 **[synthetic tests on Windows AMD64; not measured in play; Linux not compiled]**

- **SelfMod span walkers**: the five texture span routines the game patches at run time (`0x0063DC60` plain, `0x0063DA50`
  colour-keyed, `0x0063F360` lit and keyed, `0x0063F5E0` lit, `0x00640FE0` bump) run as host code (`span_kernels.c`).
  They are installed only where the routine's bytes match the fingerprint of en-116, es-117 or ptbr-117. A call that
  would cross a yield or overlap its own frame or globals runs the lifted routine instead. `water_tests` holds them byte
  for byte to the lifted routines (1500 cases, every fallback included), and Unicorn holds them to the x86 original
  (60 cases per routine). Isolated: 1.45x (bump) to 2.1x (lit and keyed). `JPT_SPAN_KERNELS=0` keeps the lifted
  routines. The log names the routines it replaced and, at exit, their calls and fallbacks.
- **Render polygon bounds** (`0x0053A4A0`): a host version passes `water_tests` byte for byte (600 cases). With the x87
  values in locals the lifted body is within 1.1-1.3x of it; it is installed since phase 4 completion (4.3).
- **DrawPrimitive on Direct3D 11**: the renderer reads the guest's vertices where they are. Before this, each draw
  converted them twice before the renderer's own translation. The `[d3d]` exit line counts these draws (`straight from
  guest vertices`). Vulkan converted once more until 4.3.
- **Frame pacing**: at exit, `gameplay pacing:` gives the frames over 16.67, 20, 25, 33.33, 50 and 100 ms, and the
  slowest unbroken 1 s, 5 s and 10 s of gameplay with the time each ended. It also gives the slow frames that had memory
  low. Up to eight `slow frame #n` lines follow: the slowest frames over 33.33 ms, each with its three largest timers,
  draws, uploads, readbacks, shader builds, file reads and memory state. The pacing line also counts the warm-up and
  stall frames that the gameplay statistics leave out. The profiler counts them, so its gameplay frame count is the sum
  (6621 = 6501 + 120 warm-up frames in log 595).

## 4.3 Performance phase 4 completion **[synthetic tests on Windows AMD64; not measured in play; Linux not compiled]**

- **`_ftol`**: the msvcrt import thunk (`0x00626B92`, `jmp [_ftol]`) runs as host code, without the import dispatch
  (about 36 ns a call; log 595's heavy window makes about 9700 calls a frame). It truncates whatever the control word,
  keeps the exact integer of a value loaded by `fild`, and returns the integer indefinite for NaN and values out of
  range. It is installed only where the thunk's bytes jump through the `_ftol` import slot. `linux_hle_tests` checks 13
  cases through both the import and the thunk; Unicorn agrees with them on the x86 original at control words 027F,
  067F, 0A7F and 0F7F (52 cases).
- **Render polygon bounds** (`0x0053A4A0`): installed through the host kernel table. `--lifted-water` keeps the lifted
  routine, as it keeps every host kernel and the `_ftol` thunk; `JPT_SPAN_KERNELS=0` covers the span walkers only.
- **Hybrid capture fill**: a Lock of a 2560x1440 target fills the CPU copy and the reference in tile-aligned bands, three
  on the resource workers and one on the guest thread, beside the tile marks. Isolated: 0.90 ms to 0.55 ms (median of
  15). The `[d3d]` capture line says when the bands ran.
- **DrawPrimitive on Vulkan**: D3DTLVERTEX vertices go to the renderer where they are, scaled to the target as the
  renderer copies them into its vertex ring (`jpt_vk_renderer_draw_scaled`). Other layouts, and vertices that are not
  4-byte aligned, are still converted once.
- **Parked textures**: a texture surface the game frees whose GPU copy is its picture is kept under its content hash
  and taken by the next surface with the same pixels, size, mip levels, palette and colour key, as on x86. Both
  renderers use it. Budget: a sixteenth of the video memory the driver gives the process, within 96-512 MB (256 MB when
  it does not say); 2048 textures at most; two minutes at most; the oldest go first. A renderer created again forgets
  them. The `[d3d]` exit line counts parked and adopted textures.

## 5. Remaining work, in priority order **[pending]**

1. **Manual gameplay coverage** **[partly done: the maintainer's development runs on Direct3D 11 and Vulkan]**: launcher,
   menus, New Game, levels, input, Alt+Tab and exit. A play-through of each of the four profiles and of the Software
   renderer is not recorded; all four profiles pass the headless boot tests.
2. **Display parity**: native-resolution 2D and HUD as on x86 (see Display above), then manual checks of windowed,
   borderless, monitor choice, DPI scaling, mouse position, Alt+Tab and Alt+Enter.
3. **Videos**: done for the build; manual playback check pending (intro, New Game, a custom level's video, Skip
   Intro, Esc). `tools\build.ps1` builds the Linux build's pinned FFmpeg (n7.1.1, LGPL-only, the Smacker
   demuxer and decoders only, `tools/ffmpeg-bootstrap.sh`) once into `build\deps\ffmpeg` with MSYS2's shell and
   clang-cl, statically against the host's DLL C runtime; no SMACKW32.DLL. It needs MSYS2 with `make` and `git`
   (`C:\msys64`) and network for the first build; without them the build warns and the game skips its videos.
4. **Direct3D 11** **[verified offscreen on WARP: d3d11_seam_tests; not confirmed in play]**: the x86 host's D3D11 renderer and ASSAO (`src/host/ddraw`) are
   the AMD64 program's GPU backend through `d3d11_seam.h` (`linux_d3d11.c`, `linux_render_host.c`), beside Vulkan behind
   the same operations of `linux_d3d.h`. The renderer keeps its own objects; the 64-bit host hands it only host memory
   (vertices, prepared BGRA textures, readback and overlay boxes), never guest structures. `auto` and `d3d11` choose it
   on Windows, as on x86; Vulkan is probed only when asked for. Water refraction, the enhanced sky, fog, ASSAO and the
   geometry bridge, MSAA, texture filtering, the render box, the render thread and the shader cache are the x86 code
   paths. A window that cannot present with D3D11 continues with Software and says so (`[renderer] ... D3D11 window
   init failed`). HD videos are the x86
   `video_hd.c` session drawn by the renderer's video pipeline (`video_gpu.c`, `d3d11_seam_present_video`), or by
   Vulkan's on Linux, with their subtitles at the window's size; Software keeps the original playback, as on x86. The
   game's perspective-textured, bump and Gouraud-lit software polygons are drawn by the GPU on the 1.0.116 lift
   (`gpu_polygons.c`, shared with x86; `JPT_GPU_POLYGONS=0` and `JPT_GPU_BUMP=0` keep them on the CPU).
   `d3d11_seam_tests` checks the seam's pixels offscreen (Windows only): presentation and overlays, fog, sky, water
   refraction, ASSAO, MSAA, texture filtering, texture lifetime, device loss, restarts, the render thread, video frames
   and GPU polygons. Neither the videos nor the GPU polygons have been confirmed in play.
5. **Packaging and migration** **[verified: test-release-check, static packaging tests; no package built]**:
   `tools\package.ps1` packages the AMD64 Release as `...-windows-x64.zip` with the x64 VC++ runtime
   (`vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll`, `msvcp140_2.dll`) and the FFmpeg licence and source offer,
   and `tools\verify-release.ps1` refuses a 32-bit program or library in it. The 64-bit program installs only a package
   whose program is x86-64 (`update_tests`). It keeps the 32-bit releases' `user_data` layout and moves an older `user`
   folder as they did. The published 32-bit launchers only ask for a `windows-x86` ZIP, so packaging also writes the
   AMD64 ZIP under that name. **[verified: `update_tests` on a synthetic 32-bit installation with the download, staging
   and install steps those launchers share with this source; the published v0.1.6 helper itself was not run]**: the
   upgrade replaces every program file, keeps game, saves, settings and custom levels, and rolls back from a failure at
   any replacement. A replacement cut off midway can leave 32-bit and 64-bit files mixed until the package is copied
   over; closing that window would need the programs to stop importing the Visual C++ runtime DLLs.
6. **Imports**: 271 of 297 bind to an implementation (245 in the host, msvcirt's 26 through the lifted DLL). The other 26
   are not reached by any headless run: the guest's Win32 dialogs and window properties (user32, 12), `WinExec`,
   `InitCommonControls` (comctl32 #17), `joyGetPosEx` (the SDL3 gamepad replaces it) and msvcrt RTTI, SEH and CRT
   helpers. A call to one stops the game with `HLE missing: module!function` in the log.
7. The shared suites not yet built for AMD64, and `linux_paths_tests` with Windows fixtures.
