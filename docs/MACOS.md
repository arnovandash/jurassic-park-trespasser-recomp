# macOS arm64 (Apple Silicon) native host

Status: **experimental, built from source only.** The POSIX host of [LINUX.md](LINUX.md) also builds and runs natively on
macOS arm64: the same lifted guest, the SDL3 window, the Vulkan renderer through MoltenVK, and the SDL3/ImGui launcher. There is
no Rosetta, Wine, CrossOver or x86 emulation; the guest stays a logical 32-bit Win32 program on a 64-bit arm64 host. No release
artifact is produced for macOS (no `.app` bundle, no signing or notarization).

Measured on an Apple M4, macOS 26.7, AppleClang 21, MoltenVK 1.4.2, on v0.1.7: 96 of 96 headless suites pass and
`--self-check` reports 22 of 22 capabilities. On v0.1.6, English Build 116 loaded Beach from a save and played at about 59 FPS
(Vulkan, 2560x1440 internal) with no stalls and a clean shutdown.

## Requirements

- An Apple Silicon Mac. Intel Macs are not tested; the `__x86_64__` branches exist but nothing was measured there.
- Xcode Command Line Tools (AppleClang) and [Homebrew](https://brew.sh):

```bash
brew install cmake ninja molten-vk vulkan-loader vulkan-headers openssl@3 ffmpeg
```

OpenSSL is found in `/opt/homebrew/opt/openssl@3` (or `/usr/local/opt/openssl@3`) when `OPENSSL_ROOT_DIR` is not set; without it
the build declares bug report transport `none`, as on Linux. Homebrew's FFmpeg is GPL, which is fine for development; the release
rule for an LGPL-only FFmpeg in [BUILD.md](BUILD.md#linux-bring-up) applies unchanged.

## Build and test

`tools/build-linux.sh` and `tools/test-linux.sh` are Linux scripts (glibc baseline, ELF checks); on macOS CMake is called
directly:

```bash
python3 tools/fetch_pcrecomp.py
python3 tools/fetch_launcher_deps.py
cmake -B build/macos-work -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DJPT_LINUX_LIFTED=ON -DJPT_LINUX_LAUNCHER=ON
cmake --build build/macos-work -j
cmake --build build/macos-work -j --target jpt_linux_tests linux_launcher_tests custom_level_tests update_tests
ctest --test-dir build/macos-work --output-on-failure
./build/macos-work/bin/trespasser_recomp --self-check
```

The suites are `EXCLUDE_FROM_ALL`: build them before `ctest`, or it reports them as not run (or runs older binaries left in the
tree). The build target reported by `--build-info` is `macos-arm64`.

## Running

```bash
./build/macos-work/bin/trespasser_recomp --game "<folder that holds versions/<id>/guest.img>"
```

Options, folders and environment variables are those of [LINUX.md](LINUX.md#running). Import a disc image or an existing
installation from the launcher's Play page, as on the other platforms. The launcher draws with SDL's Metal renderer; the game uses
Vulkan (`renderer = vulkan`), and Software remains the fallback.

## What differs from Linux

- **16 KB host pages.** Apple Silicon maps memory in 16 KB pages while the guest expects 4 KB `VirtualAlloc` /
  `VirtualProtect` granularity. `src/host64/host_os_posix.c` keeps the 4 KB logical state per guest page, applies the most
  permissive protection any 4 KB page needs to the 16 KB host page with `mprotect()`, and zero-fills decommitted ranges
  explicitly instead of relying on the host page being dropped.
- **No low 4 GB.** arm64 macOS reserves the first 4 GB of every process (`__PAGEZERO`), and the kernel refuses to start a binary
  linked with a smaller one. The runtime already places the guest window anywhere; the headless suites that map a fake guest at a
  fixed address (`RECOMP_MEM_BASE`) use `JPT_TEST_MEM_BASE` from `cmake/JptLinux.cmake`: `0x200000000` on macOS,
  `0x10000000` elsewhere.
- **Floating point and SIMD.** `-ffp-contract=off` stops Clang from fusing multiply-adds on arm64, which otherwise changes
  results the suites compare bit for bit (`texhw_tests`). The SSE2 fast paths in `src/host/ddraw/d3d_translate.c`,
  `target_sync.c` and `src/host/text_layer.c` are behind `JPT_SSE2` and use their scalar loops. The native kernels upstream
  guards by architecture (`geometry_kernels.c`, `scene_walk.c`, `polygon_submit.c`, `occlusion_kernel.c`, `polygon_partition.c`)
  run their scalar versions, and the native terrain vertex loop and SelfMod scanline routines are x86 only: on arm64 those
  calls return to the lifted code, which `water_tests` checks instead of the native path.
- **Vulkan through MoltenVK.** `vk_context.c` enables `VK_KHR_portability_enumeration` and `VK_KHR_portability_subset` when they
  are exposed. The loader is found through SDL3 as on Linux, with `/opt/homebrew/lib/libvulkan.1.dylib` and
  `libMoltenVK.dylib` as fallbacks (`vk_loader.c`, `linux_sdl_window.c`). The log names it, for example
  `GPU: Apple M4 (integrated) | driver: MoltenVK`.
- **System calls.** The crash report uses `mach-o/dyld` for the load base and code range, the arm64 `ucontext` for the faulting
  pc and sp, `pthread_threadid_np` for the host thread, and `mach_vm_region` for the fault mapping (there is no
  `/proc/self/maps`). The executable path comes from `_NSGetExecutablePath`, CPU features from `sysctlbyname`, free memory is
  estimated as half of physical memory (there is no `_SC_AVPHYS_PAGES`), and the frame pacer sleeps with a relative `nanosleep` (there is no `clock_nanosleep`).
  The memory monitor (`linux_memory.c`) reads the process from `task_info` (resident, peak, and the physical footprint as
  "private") and RAM from `hw.memsize` and the VM statistics (free, inactive and purgeable pages as available) instead of
  `/proc/self/status` and `/proc/meminfo`; the processor name in the log is the `machdep.cpu.brand_string` sysctl.
- **Launcher.** `_NSGetExecutablePath`, `sigwait`, `fcntl` and `SO_NOSIGPIPE` replace their Linux counterparts, and the native
  folder picker uses `osascript`. The AppImage self-update path is Linux only, and so are its tests.
- **File systems.** APFS is case-insensitive by default; the custom level test that needs two files whose names differ only in case
  skips that check when the file system folds them into one.

## Known limits

- Built and tested on one machine (Apple M4). Other Apple Silicon chips, other macOS versions and Intel Macs are not validated.
- No packaged release, `.app` bundle, code signing or notarization; the updater has no macOS artifact to install.
- Gamepads and audio devices beyond the built-in output were not tested by hand.
