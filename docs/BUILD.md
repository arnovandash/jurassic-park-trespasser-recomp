# Building and running

## Requirements

- Windows 10 (1903 or later) or 11, x64
- Visual Studio 2022 or later with "Desktop development with C++" and the "C++ Clang tools for Windows" component
  (x64 MSVC libraries, the Windows SDK, clang-cl, lld-link and the bundled CMake and Ninja)
- MSYS2 in `C:\msys64` (or `MSYS2_ROOT`): its shell with `make` and `git` builds the pinned FFmpeg once, and CLANG64
  (`clang++`, LLD, `llvm-objcopy`, `llvm-objdump`, `llvm-readobj`, `windres`) builds the release update helper
  (`tools\build-updater.ps1`)
- Python 3.10+ through the `py` launcher (it checks the lift archives)
- Git

No original game executable and no disc image are needed to build: the lifted builds are part of the source tree
(`lifts\`). The game data comes from your own disc through the launcher, to play (`docs/LAUNCHER.md`).

About 1.5 GB of disk: 230 MB of unpacked lifted C (three lifts), the rest build output.

The program is native 64-bit (AMD64): the host shared with Linux, with the 32-bit lifted game in its own 4 GB window
(`docs\X64_MIGRATION.md`). It has not yet been validated in gameplay and does not yet match every feature of the
published 32-bit releases. The earlier 32-bit host still builds with `-Arch x86` as the reference for that work; it needs
the x64-hosted x86 MSVC tools.

## Build

```powershell
.\tools\build.ps1 -Run      # normal command: build what is out of date, then start the launcher and the game
.\tools\build.ps1           # build only
```

Neither needs another option: the configuration is AMD64, RelWithDebInfo, built with clang-cl + lld-link in
`build\cmake\clangcl-x64`. `.\tools\run.ps1` is an optional shortcut that starts the existing
`build\cmake\clangcl-x64\bin\trespasser_recomp.exe` without building or checking anything; its arguments go to the game
unchanged. `-Run True` and `-Run $true` mean the same as `-Run`.

The original executables are development inputs only; neither the build nor the launcher nor the game opens one (see
"Regenerating a lift" below).

### What it does, in order

| Stage | Output | Runs again when |
|---|---|---|
| pcrecomp | `external\pcrecomp` | the checkout is missing, not at the commit in `config\target.json`, or `patches\pcrecomp` (applied in `series` order, recorded in `external\pcrecomp.patches`) changed |
| Lifts | `lifts\manifest.json`, `lifts\*.tar.xz` | always checked (a few hundred ms): each archive's SHA-256 against the manifest, its generator format and source metadata |
| Launcher sources | `external\imgui`, `external\trg-launcher`, `external\SDL`, `external\squirrel` | missing, at another commit than `config\launcher_deps.txt`, or `launcher\patches\` changed |
| FFmpeg | `build\deps\ffmpeg` | missing or another pin: built once by `tools/ffmpeg-bootstrap.sh` (needs network the first time); without it the build warns and skips the videos |
| CMake configure | `build\cmake\clangcl-x64\` | the cache is missing, or the configuration, `-GenOpt`, the FFmpeg prefix or the source folder changed |
| Build | `build\cmake\clangcl-x64\bin\trespasser_recomp.exe` | always asked of Ninja, which compiles only what changed |

CMake unpacks the three lifts (`lift116` for English and Russian, `lift_es117`, `lift_ptbr117`) into `src\recomp\gen`, `gen_es117`
and `gen_ptbr117` when a folder is missing or comes from another archive, then the one program, `trespasser_recomp.exe`,
carries all of them. Nothing is lifted, analysed or read from a game installation. Ninja reruns CMake by itself when
`CMakeLists.txt` or an archive changes.

Nothing is cleaned or rebuilt in full unless asked. When an archive changes, every generated file is recompiled, as it must be.

Each run of the script writes exactly one log, `build\logs\trespasser_recomp_NNN.log`, numbered one past
the highest already there (earlier `trespasser_NNN.log` count). It holds the configuration, every stage, CMake and Ninja output, and
with `-Run` the game's own output and its exit code. The terminal shows the stage lines, Ninja
progress every 20 files, warnings and errors; a failure also prints the last 40 lines of the log
and the script exits with Ninja's exit code. The game is never started when a stage fails. Logs
from before this layout stay in `logs\`.

### Options

| Option | Effect |
|---|---|
| `-Run` | after a successful build, start `trespasser_recomp.exe --run --perf-log` and wait for it (the performance telemetry is part of this development flow only) |
| `-VerboseRuntime` | with `-Run`, show the runtime output in the terminal too |
| `-Arch x86` | build the 32-bit reference host instead of the 64-bit program (`-Arch x64`, the default) |
| `-Clean` | delete this configuration's build folder first; `game\`, `lifts\` and `logs\` are kept |
| `-Config Release` | build the shipped Windows program in `build\cmake\clangcl-x64-release` (`-Arch x86`: `clangcl-x86-release`) |
| `-Toolchain auto` / `msvc` / `clang-cl` | the 64-bit program always uses clang-cl + lld-link. With `-Arch x86`: `auto` uses clang-cl for Release and MSVC for RelWithDebInfo, `msvc` keeps an MSVC build for diagnosis, `clang-cl` is refused with another `-Config` than Release |
| `-GenOpt` | advanced: optimisation of the lifted C (compiler flags only, it never regenerates the C, but changing it recompiles all of it). Default: what the build folder already uses, else `/clang:-O2`; a folder still on the former `/clang:-O1` default moves to `/clang:-O2` (`-Arch x86`: `/Od` for RelWithDebInfo, `/O2` for Release) |
| `-Trace` | `-Arch x86` only: build with `RECOMP_TRACE` (`--calltrace`, `--firsthit`) |
| `-BuildDir`, `-Jobs N` | another build folder (`-Clean` only removes folders under `build\`); parallel compile jobs |
| `-GameArgs a,b,...` | with `-Run`, passed to `trespasser_recomp.exe` in order after `--run --log-file`, for example `-GameArgs "--renderer","d3d11"` |

Equivalent manual build, from an "x64 Native Tools" developer prompt with the Visual Studio LLVM tools on `PATH`
(add `-DFFMPEG_ROOT=<prefix>` for the videos):

```bat
cmake -S . -B build\cmake\clangcl-x64 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_LINKER=lld-link
cmake --build build\cmake\clangcl-x64 --target trespasser_recomp -j 4
```

The stages can also be run by hand: `py -3 tools\fetch_pcrecomp.py`, `py -3 tools\lifts.py verify`.

The lifted code reads and writes guest memory with plain loads and stores (pcrecomp patch 0005). For a
performance comparison, `-DJPT_LIFTED_PLAIN_MEMORY=OFF` in a separate build folder keeps pcrecomp's volatile accesses.

Listing a region in `src/host/lift_region_list.h` (or a hook in `lift_hook_list.h`) changes every lift. A region needs
its first and end address in each guest map (`py -3 tools\guest_map.py es-117 ptbr-117 --write`, then
`py -3 tools\gen_guest_va.py`). Regenerate each lift with
`.\tools\generate-lift.ps1 -Profile <en-116, es-117 or ptbr-117> -Source <that build's executable>`, then run
`py -3 tools\lifts.py verify`.

Optional x64 switches, all off by default: `-DJPT_LIFTED_BACKEDGE_BARRIER=ON` (every lifted back edge is a compiler
barrier under plain guest memory; needs patches/pcrecomp/0006), `-DJPT_LIFTED_LTO=ON` (Release: ThinLTO also for the lifted
sources), and `-DJPT_PGO=generate` / `-DJPT_PGO=use -DJPT_PGO_PROFILE=<file.profdata>`; `.\tools\pgo.ps1 -Step Commands`
lists the instrumented build, collection and merge steps. `water_tests` follows `JPT_LIFTED_LTO` and `JPT_PGO`, which is how
the whole flow is checked without the game. In RelWithDebInfo the host code is compiled at `/Ob2` and the lifted C at
`/Ob1` (`-DJPT_LIFTED_INLINE=/Ob2` changes the latter).

### Release toolchain

```powershell
.\tools\build.ps1 -Config Release                   # AMD64, ThinLTO for the host libraries, build\cmake\clangcl-x64-release
.\tools\build.ps1 -Config Release -Clean            # delete that build folder first
```

The Windows release is the AMD64 program with dynamic base, high-entropy ASLR and DEP, the GUI subsystem, the icon, the
VERSIONINFO and the manifest, with the pinned LGPL FFmpeg linked statically and the x64 Visual C++ runtime beside it.
`tools\package.ps1` packages it as `...-windows-x64.zip` and refuses a build folder that is not a clang-cl + lld-link
Release with that FFmpeg, also with `-SkipBuild`; `trg-updater.exe` (CLANG64 x64) keeps its own pipeline. A 64-bit
installation never accepts a 32-bit package as an update.

The 32-bit reference host: `.\tools\build.ps1 -Arch x86` (MSVC, `build\cmake\msvc-x86`), `.\tools\build-clang-cl.ps1`
(its Release, `build\cmake\clangcl-x86-release`, also the `clang-cl-x86-release` CMake preset).

### Regenerating a lift (maintainers)

A lift only changes when the lifter, the override or hook lists or a guest map do. Then, with the original executable of that
build as a development input, `.\tools\generate-lift.ps1 -Profile es-117 -Source <path of its tpassp6.exe>` checks the executable's
SHA-256 against `config\`, analyses it when needed, lifts it and packs `lifts\<lift>.tar.xz` and `lifts\manifest.json`, which
are then committed. The original executables are not required to install or play the recomp, to build it or to make a release.

## Running

`.\tools\build.ps1 -Run` is the development loop: it builds, then starts `trespasser_recomp.exe` and stays attached until the
game exits. `.\tools\run.ps1` starts the current build without the build step. Neither starts a second copy if `trespasser_recomp.exe` from that build folder is
already running, and it cannot rebuild while one is.

The script closes its log, starts the game with `--log-file` naming that same file, and reopens
the file for appending once the game has exited, so only one process writes at a time. By default
the terminal stays concise and the runtime output is in the log only. On exit the script records
the exit code in the log and prints it with the log's path; when the exit is not 0 it names the
meaning of the host's code and prints the log's last 30 lines. The script's own exit code is the
game's. `--log-dir` or `--log-file` among the trailing arguments are ignored, with a warning.

Without the script, from the repository root:

```powershell
# Dry run: fingerprint, map, bind imports, then stop. Executes no game code, opens no window.
.\build\cmake\clangcl-x64\bin\trespasser_recomp.exe --dry-run

# The launcher (docs/LAUNCHER.md), then the game. The desktop mode is never changed.
.\build\cmake\clangcl-x64\bin\trespasser_recomp.exe
```

Settings come from `user_data\launcher\trespasser.ini`, which the launcher writes; the options below override
them for one run. `--run` is still accepted and changes nothing: starting without `--dry-run` runs
the game. The table is the 32-bit reference host's; the 64-bit program does not accept every one of these options yet
(`--help` lists its own).

| Option | Effect |
|---|---|
| `--run` | accepted for older scripts; the game runs unless `--dry-run` is given |
| `--dry-run` | fingerprint, map and bind, then stop |
| `--launcher` / `--skip-launcher` | show the launcher even when it is turned off / skip it once (it still opens when the game files are not ready); holding Shift while starting also shows it |
| `--launcher-renderer auto\|software\|direct3d11` | what draws the launcher's own window, for this run only; `software` needs no graphics driver (docs/LAUNCHER.md). The game's renderer does not change |
| `--game DIR` | game directory (default `game\`, or `TRESPASSER_GAME_DIR`) |
| `--user_data_root DIR` | user data root: `launcher\trespasser.ini`, `saves\` (the game's registry store and saves) (default `user_data\` next to the program, or `TRESPASSER_USER_DATA_ROOT`; `build.ps1 -Run` passes `build\user_data`; see `docs\user-data.md`) |
| `--log-file FILE` | append to FILE (what `build.ps1 -Run` passes) |
| `--log-dir DIR` | without `--log-file`, create the next `trespasser_NNN.log` in DIR (default `build\logs\`) |
| `--ddraw system` | call the system `ddraw.dll` instead of the compatibility layer, observing it (diagnostics only) |
| `--ddraw-cert-dialog` | show the game's legacy "DirectDraw NOT certified" dialog, which the host skips by default |
| `--original-engine-limits` | d3d11: keep the 1998 draw distance, texture sizes and texture memory (comparison runs) |
| `--debug-d3d-output texture\|vertex-color\|depth` | d3d11 diagnostics: draws show only their texture, vertex colour or depth |
| `--legacy-safemode-dialog` | keep the game's "unstable last time, Safe Mode?" prompt and its registry `Safemode` flag (off by default) |
| `--renderer software\|d3d11` | `d3d11` (default): the game's Direct3D 6 path on the GPU; `software`: its SelfMod rasteriser |
| `--render-resolution original\|720p\|1080p\|1440p\|4k\|native\|WxH` | d3d11 render resolution (default `native`; `auto` means `original`, the compatibility size) |
| `--aspect-ratio 4:3\|16:9\|16:10\|21:9\|32:9` | gameplay shape, Hor+ (default 16:9; `4:3` is the original shape) |
| `--texture-filter original\|nearest\|bilinear\|anisotropic4\|anisotropic8\|anisotropic16` | d3d11 and Vulkan texture filtering (default anisotropic16; `point`, `trilinear` for diagnostics) |
| `--msaa 0\|2\|4\|8` | d3d11 multisampling (default 4; reduced to what the GPU supports, and logged) |
| `--vsync on\|off`, `--show-fps on\|off` | VSync (default on), FPS in the title (default on) |
| `--display-mode windowed\|borderless`, `--monitor N`, `--window-size WxH`, `--presentation letterbox\|stretch` | window settings (defaults windowed, 1, 1920x1080, letterbox) |
| `--watchdog N` | stop after N seconds and report where execution was |
| `--perf-log` | performance lines every 5 s, renderer summaries every 60 s, the `perf-detail` exit and slow-frame breakdowns and a sampled guest CPU profile (diagnostics; off by default) |
| `--lifted-water` | run the lifted water, occlusion and polygon-submission functions instead of their host kernels (comparison) |
| `--native-trace` | one log line per native call (large) |
| `--callbacks` | one log line per Windows-to-guest call |
| `-- ARGS` | arguments passed to the game itself |

Exit codes of the host: 0 normal, 1 setup failed before the game started, 2 reached a function
that is not lifted, 3 fault, 4 watchdog, 5 jump to an address with no lifted entry, 6 the game
reported that it did not finish starting up, 7 the game exited with an error code of its own, 8 the
game did not leave its loops within 60 s of a close request. The
game's own `1` (WinMain's success value) is reported as 0; see "Exit codes" in `ARCHITECTURE.md`.

## Headless tests

`.\tools\test.ps1` runs all of them (and the Python and PowerShell suites, the contract checks and the repository
gates), then the Linux gate in WSL (`tools/test-linux.sh`, found and called through `wslpath`), then the Windows/Linux feature
parity, with one summary and a progress line with an ETA; `-List` shows each suite and what it covers, `-Filter <text>` runs a few. It compiles the test
programs incrementally and nothing else: no game, launcher, package or release is built; with `-Filter`, both platforms
compile only what the selected suites read. The terminal shows one progress area and a short report; everything is kept under
`build\logs\validation` (`latest\summary.txt`, `latest\validation.log` and one log per suite in the run's folder), and `-Detail` prints it all
instead. The commands below are what it runs, for running one suite by hand.

Small programs check the host without a window, a GPU device, the game or audio; they are not
part of the default build:

```powershell
ninja -C build\cmake\msvc-x86 launcher_tests host_tests gamepad_tests com_tests water_tests x87_tests override_tests_incremental override_tests_non_incremental
.\build\cmake\msvc-x86\override_tests_incremental.exe      # host overrides through stable entries: direct, alias and dispatched calls, refusals, counts
.\build\cmake\msvc-x86\override_tests_non_incremental.exe  # the same fixture linked /INCREMENTAL:NO, as Release links
py -3 -m unittest discover -s tests -p "test_stable_entries.py"  # the lift's stable-entry renaming and check
py -3 -m unittest discover -s tests -p "test_lift_hooks.py"     # lift hooks: the list, their place in front of an instruction, the check
py -3 -m unittest discover -s tests -p "test_lift_staging.py"    # staging, publishing changed files only, cleanup retries when a scanner holds a file (TRESPASSER_TEST_LIFT=1 also lifts a small closure twice)
py -3 -m unittest discover -s tests -p "test_renderer_fixed.py"  # no runtime renderer switch: the renderer is set once at start, F5 is only the minimap toggle
ninja -C build\cmake\msvc-x86 bug_report_tests process_probe_tests update_tests update_network_tests update_helper_tests
.\build\cmake\msvc-x86\bug_report_tests.exe   # Bug Report page: JSON, privacy filter, report and preview, client on a stand-in transport, nothing sent by itself; writes bug-report-request.json
.\build\cmake\msvc-x86\update_tests.exe        # auto update: versions, release JSON, SHA-256, ZIP safety, staging, install and rollback, protected paths, release asset names
.\build\cmake\msvc-x86\update_network_tests.exe # update failures against a scripted loopback HTTP server
.\build\cmake\msvc-x86\update_helper_tests.exe  # the real trg-updater.exe: waits, replaces, rolls back, restarts
$env:JPT_CPP_REQUEST = "$PWD\bug-report-request.json"; (cd server\trespasser-bug-reports; npm test)  # the Worker accepts the request the launcher builds (docs/BUG_REPORTS.md)
npm ci --prefix server\trespasser-bug-reports   # once: the Worker's dependencies, Wrangler pinned by its package-lock.json
.\tools\worker.ps1 -DryRun   # bundles the Worker with that local Wrangler, uploads nothing; without -DryRun it deploys (docs/BUG_REPORTS.md)
.\tools\build-updater.ps1      # the release update helper: MSYS2 CLANG64 x64, static, debug outside the package
.\tools\package-release.ps1   # Release build for Windows and Linux: ZIP and AppImage, each with .sha256 (local only)
.\tools\verify-release.ps1 -Path dist\<asset>.zip   # the same check on an existing ZIP
# Before publishing: scan the ZIP, trespasser_recomp.exe, trg-updater.exe and the AppImage separately (docs\RELEASE_SECURITY.md)
py -3 -m unittest discover -s tests -p "test_player_polish.py"  # gamepad icon, numbered Level Select, Bug Report and update wiring
.\build\cmake\msvc-x86\launcher_tests.exe  # settings and their migration, render sizes, Hor+, presentation, monitors, MSAA, ISO reader, disc identity, installer staging/rollback/Cancel, Play gate, pages and icons, launcher assets
$env:TRESPASSER_TEST_ISO = 'D:\images\trespasser.iso'; .\build\cmake\msvc-x86\launcher_tests.exe  # also identifies a real disc, read only
.\build\cmake\msvc-x86\host_tests.exe   # FPS counter, input/capture state machine, hotkeys, shutdown phases and quit steps, Safe Mode decisions, readback classes, render-target locations (GPU/CPU picture, captures, composites, the hybrid frame), call detection, texture formats, D3D6 -> D3D11 translation, shader compilation
.\build\cmake\msvc-x86\gamepad_tests.exe  # last device used, deadzones and drift, controller families, glyph styles, bindings and prompts (keys and gamepad), hotplug, gameplay input for CInput, menu focus
.\build\cmake\msvc-x86\com_tests.exe    # DirectDraw/Direct3D 6 COM objects through their vtables, against stubs
.\build\cmake\msvc-x86\water_tests.exe  # host kernels (water, occlusion, polygon submission) against the lifted functions, byte for byte; bump scanlines against the game's own routine (needs game\trespass.exe)
.\build\cmake\msvc-x86\x87_tests.exe    # the patched runtime: x87 ring, inline rounding against the C library, per-site call cache
ninja -C build\cmake\msvc-x86 user_data_tests
.\build\cmake\msvc-x86\user_data_tests.exe  # the portable user_data root, --user_data_root, an unwritable root (an error, no fallback), migration of the old user folder
ninja -C build\cmake\msvc-x86 l10n_tests
.\build\cmake\msvc-x86\l10n_tests.exe         # the language choice, `language` and the migration of the old settings, GameStrings, code pages 1252/1251, captions, DDF labels, the overlay's word wrap, and every language's coverage: GameStrings, captions and interface keys complete, placeholders and tokens kept, no English left, code page and Arial glyphs (--inventory lists the game's menu files)
ninja -C build\cmake\msvc-x86 stream_tests
.\build\cmake\msvc-x86\stream_tests.exe    # the embedded restored audio (manifest, sizes, SHA-256, durations), the virtual Stream.tpa over a made-up file and the player's own, the captions' timings in every language, and the lint that keeps development paths out of the project (the retail checks skip themselves without game\data\Stream.tpa)
ninja -C build\cmake\msvc-x86 stream_fix_pack
.\build\cmake\msvc-x86\stream_fix_pack.exe report|generate <retail Stream.tpa> <English Stream TPA fix> assets   # developer tool: the delta report, and assets\restored_audio and en.subtitles.txt (never run by the build)
ninja -C build\cmake\msvc-x86 translation_pack
.\build\cmake\msvc-x86\translation_pack.exe 'D:\downloads\translations' assets\translations  # developer tool: makes assets\translations from the extracted TresCom downloads (never run by the build)
.\tools\test-release-check.ps1              # tools\verify-release.ps1 refuses user data, downloaded archives and game files in a release
```

The 64-bit program has its own (`tools\test.ps1` builds and runs them under "Windows AMD64 host", with the gate's
`TMPDIR`); by hand, after `build.ps1` and with clang-cl on `PATH`:

```powershell
ninja -C build\cmake\clangcl-x64 -j 4 x64_tests linux_hle_tests
.\build\cmake\clangcl-x64\x64_tests.exe   # guest address space, pointer marshalling, leak detection, guest COM handles
```

Run suites that write files with `TMPDIR` set to an empty temporary folder; the guest suites (`linux_boot_tests`,
`linux_session_tests`, `linux_features_tests`, `linux_shutdown_tests`) read `TRESPASSER_GAME_DIR` and write only under
`build\` of their working folder.

Settings the game would keep in the registry are in `user_data\saves\recomp-registry.txt` (copied once from
`game\` when an older layout had it there). Deleting the file resets them. The port's own settings
are in `user_data\launcher\trespasser.ini`. Development runs (`build.ps1 -Run`, `run.ps1`) use `build\user_data`.

## When the run stops

| Log says | Do |
|---|---|
| `indirect transfer to 0x........, inside .text but not a lifted entry` | add the address to `config\extra_entries.json` and regenerate the lift (above) |
| `reached sub_........, which is not lifted` | regenerate that lift (above) |
| `stale lift` | the lift in this program is not the one the version needs; run `.\tools\build.ps1` (it checks `lifts\`) |
| `[bind] ... unresolved` | a DLL or export is missing on this machine; the line names it |
| `=== fault ... ===` | a real defect; the report below it is the starting point |

After changing only `src\host\`, `.\tools\build.ps1` recompiles just that.

## Linux (bring-up)

`tools/build-linux.sh` builds the Linux x86_64 executable and `tools/test-linux.sh` runs the Linux gate, headless. The Linux
host runs the game in a window (`--run`); `docs/LINUX.md` lists what exists, what was measured and what is missing.

FFmpeg (`libavformat`, `libavcodec`, `libavutil`) is optional: with it the game's Smacker videos play, without it the build works and the
game skips them. Install `libavformat-dev libavcodec-dev libavutil-dev` (Ubuntu/Debian), or point the configure step at a prefix with
`JPT_CMAKE_ARGS=-DFFMPEG_ROOT=<prefix> tools/build-linux.sh`. A release must use an LGPL-only FFmpeg (`-DJPT_FFMPEG_REQUIRE_LGPL=ON`
checks it).

The Windows build (`.\tools\build.ps1`) builds the same pinned FFmpeg itself, once, into `build\deps\ffmpeg`
(`tools/ffmpeg-bootstrap.sh` in MSYS2's shell, with clang-cl). It needs MSYS2 with `make` and `git` in `C:\msys64` (or `MSYS2_ROOT`)
and network for the first build; without them it warns and that build skips the videos.

## macOS arm64 (experimental)

The same POSIX host builds natively on Apple Silicon with Homebrew's toolchain, Vulkan through MoltenVK and the SDL3 launcher.
The Linux scripts are not used there; `docs/MACOS.md` has the CMake commands, the differences from Linux and what was measured.

## Vulkan renderer

The native Vulkan 1.2 backend (`src/vulkan/`) builds on both Windows and Linux without requiring a local Vulkan SDK:

- **Pinned headers**: Khronos Vulkan-Headers `1.3.275` (Apache-2.0) are vendored in `third_party/vulkan/`.
- **Dynamic loader**: Loaded at runtime through SDL3 (`SDL_Vulkan_LoadLibrary` / `SDL_Vulkan_GetVkGetInstanceProcAddr`) with an `SDL_LoadObject` headless fallback; neither Windows nor Linux links directly against `vulkan-1.lib` or `libvulkan.so.1`.
- **Precompiled shaders**: GLSL 450 sources under `src/vulkan/shaders/` are precompiled to Vulkan 1.2 SPIR-V in `src/vulkan/vk_shader_spv.inc` via `tools/compile_vk_shaders.py` (`glslangValidator` + `spirv-val`), so runtime builds need no shader compiler.
- **Backend selection (`renderer`)**: `auto` (default), `d3d11`, `vulkan`, `software`. On Windows, `auto` selects Direct3D 11 to preserve existing behaviour while Vulkan is also selectable via `renderer = vulkan` or `--renderer vulkan`. On Linux, `auto` selects Vulkan when a compatible device is present and falls back to Software with a logged reason when Vulkan is unavailable (`d3d11` is reported unavailable on Linux).
- **GPU selection (`graphics_card` / `--graphics-card`)**: `auto` prefers a usable discrete GPU over integrated/virtual/CPU devices (respecting `DRI_PRIME`, `MESA_VK_DEVICE_SELECT`, `VK_LOADER_DEVICE_SELECT`, and `__NV_PRIME_RENDER_OFFLOAD` when set). Explicit selection matches disambiguated adapter labels, `vendor:device`, stable `vendor:device:uuid8` IDs, or full 32-hex device UUIDs.
- **Pipeline cache**: Stored under `<user_data>/cache/vulkan_pipeline.cache` (never inside a read-only install/AppImage directory) and discarded cleanly if vendor/device/UUID validation fails.
- **Known limitations**: Steam Deck hardware validation remains; the Linux AppImage is packaged by `tools\package-release.ps1` (the Linux launcher, portable folders, application identity and AppImage are in `docs/LINUX.md`); HDR is not added; D3D11 remains the primary Windows backend until Vulkan proves full manual runtime parity.
