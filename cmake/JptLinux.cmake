# The 64-bit host build: native Linux x86_64 (tools/build-linux.sh) and native Windows AMD64 (tools/build.ps1 -Arch x64,
# clang-cl). The Windows x86 build (native32) never reads this file.
#
# The guest stays a 32-bit Win32 program laid out in one 4 GB window of a 64-bit process (src/host64); the lifted C is
# compiled for x86_64 with guest addresses based on that window. Both 64-bit platforms run the same guest execution model
# and HLE (src/linux); Windows adds only its POSIX substitutes (src/compat/win64). Targets:
#   jpt_host64        guest address space, pointer marshalling, thunks (src/host64)
#   jpt_common_linux  settings, display maths, user data, guest path resolution, registry store, synchronisation
#   trespasser_recomp the Linux executable: guest bring-up, import binding and the Linux HLE (src/linux)
#   <name>_tests      headless suites (ctest; SDL_AUDIODRIVER=dummy), built by the target jpt_linux_tests
#   jpt_lifted_linux  the lifted guest, compiled for x86_64 (JPT_LINUX_LIFTED)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "the 64-bit host is a 64-bit process: guest addresses are 32-bit offsets into a 4 GB window")
endif()
if(WIN32 AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
  message(FATAL_ERROR "the Windows AMD64 host is built with clang-cl (tools/build.ps1 -Arch x64): the shared host uses GNU C atomics")
endif()

option(JPT_LINUX_LIFTED "compile and link the lifted guest (about a minute at -O0, several at -O2)" ON)
option(JPT_LINUX_SANITIZE "build the host and the suites with AddressSanitizer and UndefinedBehaviorSanitizer (the lifted guest stays plain)" OFF)
option(JPT_LINUX_SDL_VIDEO "build SDL3 with its video and joystick subsystems (the window and the gamepad)" ON)
option(JPT_LINUX_LAUNCHER "build the launcher (TRG Launcher over SDL3 and Dear ImGui) into the executable; needs JPT_LINUX_SDL_VIDEO" ON)
if(WIN32)
  set(_gen_opt_default "/clang:-O2")
  set(_gen_opt_former "/clang:-O1")
else()
  set(_gen_opt_default "-O2")
  set(_gen_opt_former "-O1")
endif()
set(JPT_LINUX_GEN_OPT "${_gen_opt_default}" CACHE STRING "optimisation of the lifted C")
# A folder configured before (PCRECOMP is cached by the line below) on the former default follows the new one; a value
# given to a new folder, or chosen after this, is kept.
if(DEFINED CACHE{PCRECOMP} AND NOT JPT_LINUX_GEN_OPT_POLICY STREQUAL "2" AND JPT_LINUX_GEN_OPT STREQUAL _gen_opt_former)
  set(JPT_LINUX_GEN_OPT "${_gen_opt_default}" CACHE STRING "optimisation of the lifted C" FORCE)
endif()
set(JPT_LINUX_GEN_OPT_POLICY 2 CACHE INTERNAL "")
set(PCRECOMP "${CMAKE_SOURCE_DIR}/external/pcrecomp" CACHE PATH "pcrecomp checkout (tools/fetch_pcrecomp.py)")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
set(JPT_REPO_ROOT "${CMAKE_SOURCE_DIR}")
include(JptLifts)
include(JptAudio)
find_package(Threads REQUIRED)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
add_compile_definitions(JPT_HOST64=1)
if(WIN32)
  # clang-cl: /W4 is clang's -Wall -Wextra. The POSIX headers the shared host includes come from src/compat/win64.
  # RelWithDebInfo's /Ob1 expands only `inline` functions, which the kernels' helpers are not (water_tests: the water step
  # takes 0.93 ms there and 0.32 ms at /Ob2); host code takes /Ob2 as Release does. The lifted C of RelWithDebInfo stays at
  # JPT_LIFTED_INLINE (/Ob1 as measured before; /Ob2 for an A/B); Release's lifted code is /Ob2 as it was.
  foreach(_lang C CXX)
    string(REPLACE "/Ob1" "/Ob2" CMAKE_${_lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${_lang}_FLAGS_RELWITHDEBINFO}")
  endforeach()
  set(JPT_LIFTED_INLINE "/Ob1" CACHE STRING "inline level of the lifted C in RelWithDebInfo")
  set(JPT_LIFTED_INLINE_FLAG "$<$<CONFIG:RelWithDebInfo>:${JPT_LIFTED_INLINE}>")
  set(JPT_LINUX_WARNINGS /W4 /WX -Wshadow)
  set(JPT_LINUX_COMPAT /FI${CMAKE_SOURCE_DIR}/src/common/jpt_compat.h)
  set(JPT_NO_WARNINGS /w)
  set(JPT_LIBM "")
  set(JPT_CXX_NO_RTTI /GR-)
  set(JPT_CXX_WARNINGS /W4 /WX)
  set(JPT_CXX_LAX_WARNINGS /W4)
  set(JPT_STATIC_CXX_RUNTIME "")
  set(JPT_PREFIX_MAP /clang:-ffile-prefix-map=)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS NOMINMAX)
  include_directories(BEFORE SYSTEM ${CMAKE_SOURCE_DIR}/src/compat/win64)
  # Files are binary by default, as on POSIX (open, fopen without "t").
  add_link_options(binmode.obj)
  if(JPT_LINUX_SANITIZE)
    message(FATAL_ERROR "JPT_LINUX_SANITIZE is for the Linux build")
  endif()
else()
  set(JPT_LIFTED_INLINE_FLAG "")
  set(JPT_LINUX_WARNINGS -Wall -Wextra -Wshadow -Wpedantic -Werror)
  set(JPT_LINUX_COMPAT -include ${CMAKE_SOURCE_DIR}/src/common/jpt_compat.h)
  set(JPT_NO_WARNINGS -w)
  set(JPT_LIBM m)
  set(JPT_CXX_NO_RTTI -fno-exceptions -fno-rtti)
  set(JPT_CXX_WARNINGS -Wall -Wextra -Werror)
  set(JPT_CXX_LAX_WARNINGS -Wall -Wextra)
  if(APPLE)
    # macOS has no static libstdc++/libgcc: the program links the system's libc++.
    set(JPT_STATIC_CXX_RUNTIME "")
  else()
    set(JPT_STATIC_CXX_RUNTIME -static-libstdc++ -static-libgcc)
  endif()
  set(JPT_PREFIX_MAP -ffile-prefix-map=)
  # No fused multiply-add contraction (arm64 Clang would fuse by default): the suites compare results bit for bit.
  add_compile_options(-ffp-contract=off)
endif()
if(JPT_LINUX_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined)
endif()
# No path of this machine in any artifact: debug info and __FILE__ name the source and build trees relatively.
add_compile_options(${JPT_PREFIX_MAP}${CMAKE_SOURCE_DIR}=. ${JPT_PREFIX_MAP}${CMAKE_BINARY_DIR}=build)
if(FFMPEG_ROOT)
  add_compile_options(${JPT_PREFIX_MAP}${FFMPEG_ROOT}=ffmpeg)
endif()

# SDL3 from the pinned checkout, static: the window, the keyboard and mouse, the gamepad and the audio come from it and
# SDL chooses the window system and the audio driver itself.
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_RENDER ON CACHE BOOL "" FORCE)
# Windows keeps the subsystems the Windows x86 build has (HIDAPI, haptics: the same gamepads and rumble).
if(NOT WIN32)
  set(SDL_GPU OFF CACHE BOOL "" FORCE)
  set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
  set(SDL_HAPTIC OFF CACHE BOOL "" FORCE)
  set(SDL_HIDAPI OFF CACHE BOOL "" FORCE)
  set(SDL_POWER OFF CACHE BOOL "" FORCE)
  set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
  set(SDL_DIALOG OFF CACHE BOOL "" FORCE)
  set(SDL_TRAY OFF CACHE BOOL "" FORCE)
  if(NOT APPLE)
    set(SDL_UNIX_CONSOLE_BUILD ON CACHE BOOL "" FORCE)
  endif()
endif()
if(JPT_LINUX_SDL_VIDEO)
  set(SDL_VIDEO ON CACHE BOOL "" FORCE)
  set(SDL_JOYSTICK ON CACHE BOOL "" FORCE)
else()
  set(SDL_VIDEO OFF CACHE BOOL "" FORCE)
  set(SDL_JOYSTICK OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory("${CMAKE_SOURCE_DIR}/external/SDL" "${CMAKE_BINARY_DIR}/SDL" EXCLUDE_FROM_ALL)

if(WIN32)
  set(JPT_HOST_OS_SOURCE src/host64/host_os_win.c)
  set(JPT_FS_SOURCE src/common/jpt_fs_win.c)
else()
  set(JPT_HOST_OS_SOURCE src/host64/host_os_posix.c)
  set(JPT_FS_SOURCE src/common/jpt_fs_posix.c)
endif()
add_library(jpt_host64 STATIC
  src/host64/guest_memory.c src/host64/guest_ptr.c src/host64/guest_thunks.c ${JPT_HOST_OS_SOURCE})
target_include_directories(jpt_host64 PUBLIC src/host64 ${PCRECOMP}/runtime/win32hle)
target_compile_options(jpt_host64 PRIVATE ${JPT_LINUX_WARNINGS})
target_link_libraries(jpt_host64 PUBLIC Threads::Threads)

# The window icon, embedded so the executable needs no icon theme or AppImage integration (packaging/icons/app-icon-256.png).
set(JPT_APP_ICON_C ${CMAKE_BINARY_DIR}/generated/jpt_app_icon.c)
add_custom_command(OUTPUT ${JPT_APP_ICON_C}
  COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_SOURCE_DIR}/packaging/icons/app-icon-256.png -DOUTPUT=${JPT_APP_ICON_C}
          -DSYMBOL=jpt_app_icon_png -P ${CMAKE_SOURCE_DIR}/cmake/embed_binary.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/cmake/embed_binary.cmake ${CMAKE_SOURCE_DIR}/packaging/icons/app-icon-256.png
  COMMENT "embedding the window icon")
set_source_files_properties(${JPT_APP_ICON_C} PROPERTIES COMPILE_OPTIONS "${JPT_NO_WARNINGS}")

add_library(jpt_common_linux STATIC
  src/common/jpt_hash.c src/common/jpt_game_version.c src/common/jpt_lift_meta.c src/common/jpt_string_table.c
  src/common/jpt_restored_audio.c src/common/jpt_cheats.c src/common/jpt_config.c src/common/jpt_display.c
  src/common/jpt_gamepad.c src/common/jpt_prompt_text.c src/common/jpt_l10n.c src/common/jpt_tr.c
  src/common/jpt_video_subtitles.c src/common/jpt_user_data.c src/common/jpt_port.c src/common/jpt_gpu.c src/common/jpt_monitors_sdl.c src/common/jpt_app_identity.c ${JPT_APP_ICON_C} ${JPT_FS_SOURCE} src/common/jpt_vpath.c
  src/common/jpt_custom_level.c src/common/jpt_endgame.c src/common/jpt_sky.c src/common/jpt_picture.c src/common/jpt_lit.c src/common/jpt_texhw.c src/common/jpt_szdd.c src/common/jpt_scene.c src/common/jpt_level_features.c src/common/jpt_level_compat.c src/common/jpt_content_exclusion.c src/common/jpt_alloc.c src/common/jpt_groff.c src/common/jpt_level_world.c src/common/jpt_save.c src/common/jpt_level_gate.c src/common/jpt_level_session.c src/common/jpt_launch_handoff.c
  src/common/jpt_reg_store.c src/common/jpt_sync.c src/common/jpt_renderer.c src/common/jpt_present_policy.c
  src/common/jpt_render_queue.c src/common/jpt_worker_pool.c src/common/jpt_blob_cache.c src/common/jpt_frame_pacer.c src/common/jpt_perf_policy.c)
target_include_directories(jpt_common_linux PUBLIC src/common)
target_sources(jpt_common_linux PRIVATE src/common/jpt_geometry_bridge.c src/common/jpt_mesh.c src/common/jpt_guest_dep.c src/common/jpt_wtd.c)
if(WIN32)
  target_sources(jpt_common_linux PRIVATE src/compat/win64/posix_win.c)
  # jpt_gpu.c and the launcher name the graphics cards through DXGI, as the x86 program does.
  target_link_libraries(jpt_common_linux PUBLIC dxgi d3d11 dxguid)
endif()
target_compile_options(jpt_common_linux PRIVATE ${JPT_LINUX_WARNINGS} ${JPT_LINUX_COMPAT})
target_link_libraries(jpt_common_linux PUBLIC SDL3::SDL3-static ${JPT_LIBM})

add_library(jpt_vulkan_linux STATIC
  src/vulkan/vk_policy.c src/vulkan/vk_loader.c src/vulkan/vk_alloc.c
  src/vulkan/vk_context.c src/vulkan/vk_swapchain.c src/vulkan/vk_shaders.c
  src/vulkan/vk_renderer.c src/host/ao_policy.c)
target_include_directories(jpt_vulkan_linux PUBLIC src/vulkan)
target_include_directories(jpt_vulkan_linux SYSTEM PUBLIC third_party/vulkan)
target_include_directories(jpt_vulkan_linux PRIVATE src/host)
target_compile_options(jpt_vulkan_linux PRIVATE ${JPT_LINUX_WARNINGS} ${JPT_LINUX_COMPAT})
target_link_libraries(jpt_vulkan_linux PUBLIC jpt_common_linux SDL3::SDL3-static ${JPT_LIBM})

# The fixed host address of the fake guest window in the headless tests. macOS arm64 reserves the low 4 GB (__PAGEZERO)
# and refuses a smaller one, so the window goes above it there.
if(APPLE)
  set(JPT_TEST_MEM_BASE 0x200000000ull)
else()
  set(JPT_TEST_MEM_BASE 0x10000000u)
endif()
set(JPT_RECOMP_DEFINES RECOMP_LOCAL_REGS RECOMP_X87_RING RECOMP_X87_RING_DEPTH RECOMP_ICALL_SITE_RANGE)
# Lifted code only: the x87 values a function pushes stay in its locals until a call, hook or return hands them to the
# ring, whose stores any guest store may alias (water_tests: byte-exact, 3-5x on the float kernels). The host kernels
# reproduce the ring and refuse it.
set(JPT_RECOMP_LIFTED_DEFINES RECOMP_X87_LOCAL)
# Guest memory as plain loads and stores in lifted code; OFF keeps pcrecomp's volatile accesses for an A/B build.
option(JPT_LIFTED_PLAIN_MEMORY "Lifted code reads and writes guest memory without volatile" ON)
if(JPT_LIFTED_PLAIN_MEMORY)
  file(STRINGS "${PCRECOMP}/runtime/recomp32/recomp_types.h" _plain_memory REGEX "RECOMP_MEM_PLAIN" LIMIT_COUNT 1)
  if(NOT _plain_memory)
    message(FATAL_ERROR "pcrecomp at ${PCRECOMP} lacks patches/pcrecomp/0005: run `py -3 tools/fetch_pcrecomp.py`")
  endif()
  list(APPEND JPT_RECOMP_LIFTED_DEFINES RECOMP_MEM_PLAIN)
  # Every back edge of lifted code also a compiler barrier (patches/pcrecomp/0006): a loop reloads guest memory on each
  # iteration. It defines no race; it costs registers held across loops.
  option(JPT_LIFTED_BACKEDGE_BARRIER "Lifted back edges are compiler barriers under plain guest memory" OFF)
  if(JPT_LIFTED_BACKEDGE_BARRIER)
    file(STRINGS "${PCRECOMP}/runtime/recomp32/recomp_types.h" _backedge_barrier REGEX "RECOMP_MEM_PLAIN_BARRIER" LIMIT_COUNT 1)
    if(NOT _backedge_barrier)
      message(FATAL_ERROR "pcrecomp at ${PCRECOMP} lacks patches/pcrecomp/0006: run `py -3 tools/fetch_pcrecomp.py`")
    endif()
    list(APPEND JPT_RECOMP_LIFTED_DEFINES RECOMP_MEM_PLAIN_BARRIER)
  endif()
endif()
set(AUDIO_DIR ${CMAKE_SOURCE_DIR}/src/host/audio)
set(JPT_AUDIO_CORE ${AUDIO_DIR}/audio_policy.c ${AUDIO_DIR}/audio_pacer.c ${AUDIO_DIR}/audio_mixer.c ${AUDIO_DIR}/audio_spatial.c
  ${AUDIO_DIR}/audio_sync.c ${AUDIO_DIR}/dsound_compat.c)
set(JPT_LINUX_FONT_C ${CMAKE_BINARY_DIR}/generated/lx_font_data.c)
add_custom_command(OUTPUT ${JPT_LINUX_FONT_C}
  COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_SOURCE_DIR}/external/imgui/misc/fonts/DroidSans.ttf -DOUTPUT=${JPT_LINUX_FONT_C}
          -DSYMBOL=lx_font_data -P ${CMAKE_SOURCE_DIR}/cmake/embed_binary.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/cmake/embed_binary.cmake ${CMAKE_SOURCE_DIR}/external/imgui/misc/fonts/DroidSans.ttf
  COMMENT "embedding the text face")
# The translated text and the restored audio, embedded as in the Windows build (assets/translations, assets/restored_audio).
function(jpt_embed_directory glob_expr list_file source_file symbol)
  file(GLOB inputs CONFIGURE_DEPENDS ${glob_expr})
  list(SORT inputs)
  file(CONFIGURE OUTPUT ${list_file} CONTENT "${inputs}")
  add_custom_command(OUTPUT ${source_file}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${list_file} -DOUTPUT=${source_file} -DSYMBOL=${symbol}
            -P ${CMAKE_SOURCE_DIR}/cmake/embed_files_c.cmake
    DEPENDS ${list_file} ${inputs} ${CMAKE_SOURCE_DIR}/cmake/embed_files_c.cmake
    COMMENT "embedding ${symbol}")
endfunction()
set(JPT_LINUX_TRANSLATIONS_C ${CMAKE_BINARY_DIR}/generated/lx_translations.c)
set(JPT_LINUX_RESTORED_C ${CMAKE_BINARY_DIR}/generated/lx_restored_audio.c)
jpt_embed_directory("${CMAKE_SOURCE_DIR}/assets/translations/*.txt" ${CMAKE_BINARY_DIR}/generated/lx_translations.txt
                    ${JPT_LINUX_TRANSLATIONS_C} lx_translation_files)
jpt_embed_directory("${CMAKE_SOURCE_DIR}/assets/restored_audio/*" ${CMAKE_BINARY_DIR}/generated/lx_restored_audio.txt
                    ${JPT_LINUX_RESTORED_C} lx_restored_audio_files)
set(JPT_STREAM_SOURCES src/host/file_readahead.c src/host/stream_pack.c src/host/stream_vfile.c src/host/tpa_merge.c src/linux/linux_assets.c
                       ${JPT_LINUX_TRANSLATIONS_C} ${JPT_LINUX_RESTORED_C})
# The host features written against guest_abi.h (src/host/guest_abi.h): the same sources the Windows host builds, over the Linux
# implementation of that interface (src/linux/linux_host.c, linux_overrides.c).
set(JPT_GUEST_FEATURE_SOURCES src/host/geometry_guest.c src/host/continuous_3d.c
  src/host/guest_features.c src/host/endgame.c src/host/ai_activities.c src/host/ce_particles.c src/host/guest_regs.c src/host/host_code.c src/host/scene_options.c src/host/terrain_shadows.c src/host/ce_gameplay.c src/host/active_ai.c src/host/active_ai_policy.c src/host/ai_vocals.c src/host/scene_scripts.c src/host/sky_layers.c src/host/texhw_guest.c src/host/level_actions.c src/host/level_actions_world.c src/host/level_actions_policy.c src/host/level_session.c src/host/script_engine.c
  src/host/patch117.c src/host/patch117_objects.c src/host/patch117_physics.c src/host/patch117_player.c
  src/host/patch117_rules.c src/host/patch117_policy.c src/host/physics_fixes.c src/host/physics_watch.c
  src/host/physics_watch_policy.c src/host/terrain_quality.c src/host/stable_terrain.c src/host/terrain_native.c src/host/engine_heaps.c src/host/level_abort.c src/host/missing_textures.c src/host/widescreen.c src/host/fov_policy.c
  src/host/perf_sections.c src/host/frame_metrics.c src/host/frame_pacing.c src/host/resource_workers.c src/host/override_registry.c src/host/menu_audio.c src/host/menu_audio_policy.c src/host/cheats.c src/host/cheats_policy.c src/host/console_cheats.c src/host/console_cheats_policy.c src/host/skip_intro.c
  src/host/debug_menu.c src/host/debug_menu_policy.c src/host/objectives.c src/host/custom_level_guide.c
  src/host/objective_policy.c src/host/overlay.c src/host/overlay_policy.c
  src/host/overlay_text.c src/host/guest_ui_actions.c src/host/guest_kernels.c src/host/water_kernels.c src/host/occlusion_kernel.c src/host/polygon_submit.c src/host/vertex_shade.c src/host/span_kernels.c src/host/render_bounds.c src/host/polygon_partition.c src/host/early_transparent.c src/host/mesh_draw.c src/host/polygon_sort.c src/host/lift_regions.c src/host/geometry_kernels.c src/host/scene_walk.c
  src/linux/linux_host.c src/linux/linux_game_text.c src/host/game_text.c src/host/text_layout.c src/linux/linux_overrides.c src/host/engine_limits.c src/host/planar_gradient.c src/linux/linux_features.c src/linux/linux_panel.c src/host/l10n.c)

# Dear ImGui and the host's panel code (src/host/debug_menu_panel.cpp, the one the Windows host draws with) over a CPU backend
# (src/host/imgui_software.cpp). C++17 without exceptions or RTTI; the C++ runtime is linked statically, so the executable needs no
# libstdc++ of the machine.
set(JPT_IMGUI_DIR ${CMAKE_SOURCE_DIR}/external/imgui)
add_library(jpt_imgui_linux STATIC ${JPT_IMGUI_DIR}/imgui.cpp ${JPT_IMGUI_DIR}/imgui_draw.cpp ${JPT_IMGUI_DIR}/imgui_tables.cpp
  ${JPT_IMGUI_DIR}/imgui_widgets.cpp)
target_include_directories(jpt_imgui_linux SYSTEM PUBLIC ${JPT_IMGUI_DIR})
set_target_properties(jpt_imgui_linux PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(jpt_imgui_linux PRIVATE ${JPT_NO_WARNINGS} ${JPT_CXX_NO_RTTI})
if(WIN32)
  # The HUD and menus draw on the renderer's own device, as the 32-bit Direct3D 11 host draws them (debug_menu_panel.cpp dmp_draw).
  target_sources(jpt_imgui_linux PRIVATE ${JPT_IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
  target_link_libraries(jpt_imgui_linux PUBLIC d3d11 d3dcompiler)
endif()
add_library(jpt_panel_model_linux STATIC src/host/minimap.c src/host/minimap_terrain.c src/host/compass_policy.c src/host/debug_menu_layout.c)
target_include_directories(jpt_panel_model_linux PUBLIC src/host)
target_compile_options(jpt_panel_model_linux PRIVATE ${JPT_LINUX_WARNINGS} ${JPT_LINUX_COMPAT})
target_link_libraries(jpt_panel_model_linux PUBLIC jpt_common_linux)
add_library(jpt_panel_linux STATIC src/host/debug_menu_panel.cpp src/host/imgui_software.cpp)
target_include_directories(jpt_panel_linux PUBLIC src/host)
target_include_directories(jpt_panel_linux PRIVATE src/common)
set_target_properties(jpt_panel_linux PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(jpt_panel_linux PRIVATE ${JPT_CXX_WARNINGS} ${JPT_CXX_NO_RTTI} ${JPT_LINUX_COMPAT})
target_link_libraries(jpt_panel_linux PUBLIC jpt_imgui_linux jpt_panel_model_linux)

add_library(jpt_linux_core STATIC ${JPT_STREAM_SOURCES} src/linux/linux_hle.c src/linux/linux_paths.c src/linux/linux_args.c src/linux/linux_display.c src/linux/linux_log.c src/linux/linux_crash.c src/linux/linux_shutdown.c src/linux/linux_guest_quit.c src/linux/linux_spine.c src/linux/linux_guest_profile.c src/linux/linux_memory.c src/linux/linux_telemetry.c src/linux/linux_msvcrt.c src/linux/linux_modules.c src/linux/linux_msvcrt_io.c src/linux/linux_user32.c src/linux/linux_advapi32.c src/linux/linux_signatures.c src/linux/linux_processor.c src/linux/linux_window.c src/linux/linux_screen.c src/linux/linux_gdi32.c src/linux/linux_text.c src/linux/linux_stb_truetype.c ${JPT_LINUX_FONT_C} src/linux/linux_dsound.c src/linux/linux_smack.c src/linux/linux_video_subtitles.c src/linux/linux_video_hd.c src/host/video_hd.c src/host/video_layout.c src/linux/linux_mouse.c src/linux/linux_guest_ui.c src/linux/linux_overlay.c src/linux/linux_quick.c src/linux/linux_hostkeys.c src/linux/linux_settings.c src/host/guest_ui_model.c src/host/host_policy.c src/host/ce_policy.c src/host/window_title.c ${JPT_GUEST_FEATURE_SOURCES} ${JPT_AUDIO_CORE} ${AUDIO_DIR}/sdl_audio.c ${JPT_SMACKER_PORTABLE_SOURCES} src/linux/linux_ddraw.c src/linux/linux_d3d.c src/linux/linux_d3d_target.c src/linux/linux_replay.c src/linux/linux_d3d_guest.c src/linux/linux_vulkan.c src/host/ce_effects.c src/host/ddraw/d3d_translate.c src/host/ddraw/target_sync.c src/host/ddraw/texture_park.c src/host/text_layer.c src/host/gpu_polygons.c src/host/texture_gpu_policy.c src/linux/linux_lz32.c src/linux/linux_resource.c)
if(JPT_LINUX_SDL_VIDEO)
  target_sources(jpt_linux_core PRIVATE src/linux/linux_sdl_window.c src/linux/linux_gamepad.c src/host/pad_sdl.c src/host/gamepad_policy.c src/host/gamepad_ui.c src/host/gamepad_menu.c src/host/frontend_layout.c src/host/frontend_assets.c src/host/frontend_art.c src/host/frontend_plaque.c src/host/frontend_text_stb.c src/host/loading_layout.c src/host/pad_glyphs.c src/host/save_preview.c src/host/frontend_hd.c src/host/loading_hd.c src/linux/linux_frontend.c src/host/tutorial_prompts.c src/linux/linux_prompts.c src/host/ui_canvas.c src/linux/linux_ui_canvas.c)
  target_compile_definitions(jpt_linux_core PUBLIC JPT_LINUX_SDL_VIDEO=1)
endif()
target_include_directories(jpt_linux_core PUBLIC src/linux src/host src/common)
target_include_directories(jpt_linux_core PRIVATE external/imgui)
target_include_directories(jpt_linux_core PUBLIC ${AUDIO_DIR} src/host/video)
jpt_smacker_use_ffmpeg(jpt_linux_core)
set_source_files_properties(src/linux/linux_crash.c PROPERTIES COMPILE_DEFINITIONS _GNU_SOURCE)
set_source_files_properties(src/host/save_preview.c PROPERTIES COMPILE_OPTIONS "-I${CMAKE_SOURCE_DIR}/external/SDL/src/video")
set_source_files_properties(src/linux/linux_stb_truetype.c ${JPT_LINUX_FONT_C} ${JPT_LINUX_TRANSLATIONS_C} ${JPT_LINUX_RESTORED_C} PROPERTIES COMPILE_OPTIONS "${JPT_NO_WARNINGS}")
target_include_directories(jpt_linux_core SYSTEM PUBLIC ${PCRECOMP}/runtime/recomp32)
target_compile_definitions(jpt_linux_core PUBLIC ${JPT_RECOMP_DEFINES} JPT_LIFTED_X87_LOCAL)
target_compile_options(jpt_linux_core PRIVATE ${JPT_LINUX_WARNINGS} ${JPT_LINUX_COMPAT})
target_link_libraries(jpt_linux_core PUBLIC jpt_script jpt_panel_linux jpt_vulkan_linux jpt_host64 jpt_common_linux jpt_profile_linux)
target_link_options(jpt_linux_core PUBLIC ${JPT_STATIC_CXX_RUNTIME})
if(WIN32)
  # Save previews keep the Windows build's JPEG files (WIC), so both Windows hosts read each other's.
  target_link_libraries(jpt_linux_core PUBLIC windowscodecs ole32 uuid)
  target_sources(jpt_linux_core PRIVATE src/host/crash_dump.c)
endif()
if(WIN32 AND JPT_LINUX_SDL_VIDEO)
  # Direct3D 11, the Windows default as on the x86 host: its renderer and Intel ASSAO (third_party/assao) behind the GPU
  # operations of src/linux/linux_d3d.h (src/linux/linux_d3d11.c over src/host/ddraw/d3d11_seam.h).
  set(JPT_ASSAO_DIR "${CMAKE_SOURCE_DIR}/third_party/assao")
  set(JPT_ASSAO_SHADER_LIST ${CMAKE_BINARY_DIR}/generated/assao_shader.txt)
  file(CONFIGURE OUTPUT ${JPT_ASSAO_SHADER_LIST} CONTENT "${JPT_ASSAO_DIR}/ASSAO.hlsl")
  set(JPT_ASSAO_SHADER_SOURCE ${CMAKE_BINARY_DIR}/generated/assao_shader_data.cpp)
  add_custom_command(OUTPUT ${JPT_ASSAO_SHADER_SOURCE}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${JPT_ASSAO_SHADER_LIST} -DOUTPUT=${JPT_ASSAO_SHADER_SOURCE}
            -DSYMBOL=kAssaoShaderFiles -P ${CMAKE_SOURCE_DIR}/launcher/embed_files.cmake
    DEPENDS ${JPT_ASSAO_SHADER_LIST} ${JPT_ASSAO_DIR}/ASSAO.hlsl ${CMAKE_SOURCE_DIR}/launcher/embed_files.cmake
    COMMENT "embedding ASSAO.hlsl")
  add_library(jpt_assao_x64 STATIC ${JPT_ASSAO_DIR}/ASSAODX11.cpp src/host/ddraw/assao_host.cpp src/host/ddraw/assao_shader.cpp
    ${JPT_ASSAO_SHADER_SOURCE})
  target_include_directories(jpt_assao_x64 PUBLIC ${JPT_ASSAO_DIR} PRIVATE src/host/ddraw src/host src/common launcher)
  target_compile_definitions(jpt_assao_x64 PRIVATE NDEBUG ASSAO_SHADER_ERROR_HANDLER=assao_shader_error)
  set_target_properties(jpt_assao_x64 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
  target_compile_options(jpt_assao_x64 PRIVATE ${JPT_CXX_WARNINGS} ${JPT_CXX_NO_RTTI} ${JPT_LINUX_COMPAT})
  set_source_files_properties(${JPT_ASSAO_DIR}/ASSAODX11.cpp ${JPT_ASSAO_SHADER_SOURCE} PROPERTIES COMPILE_OPTIONS "${JPT_NO_WARNINGS}")
  target_link_libraries(jpt_assao_x64 PUBLIC d3d11 d3dcompiler dxguid)

  target_sources(jpt_linux_core PRIVATE src/linux/linux_d3d11.c src/linux/linux_render_host.c src/host/ddraw/d3d11_renderer.c
    src/host/ddraw/d3d11_present.c src/host/ddraw/d3d11_render_thread.c src/host/ddraw/d3d11_shaders.c
    src/host/ddraw/page_guard.c src/host/ddraw/page_arena.c src/host/ddraw/dd_common.c src/host/ddraw/video_gpu.c)
  target_include_directories(jpt_linux_core PRIVATE src/host/ddraw)
  target_compile_definitions(jpt_linux_core PRIVATE JPT_LX_D3D11=1)
  target_link_libraries(jpt_linux_core PUBLIC jpt_assao_x64 d3d11 dxgi d3dcompiler dxguid)
endif()

add_library(jpt_profile_linux STATIC src/host/active_profile.c src/host/profiles/guest_profile_data.c)
target_include_directories(jpt_profile_linux PUBLIC src/host)
target_link_libraries(jpt_profile_linux PUBLIC jpt_common_linux)
target_compile_options(jpt_profile_linux PRIVATE ${JPT_LINUX_WARNINGS} ${JPT_LINUX_COMPAT})

# ---- headless suites ----------------------------------------------------------------------------------------------
enable_testing()
add_custom_target(jpt_linux_tests)

if(WIN32)
  set(JPT_HOST64_MANIFEST ${CMAKE_SOURCE_DIR}/src/compat/win64/host64.manifest)
else()
  set(JPT_HOST64_MANIFEST "")
endif()

function(jpt_linux_test name)
  cmake_parse_arguments(T "TEST_WARNINGS_ONLY" "" "SOURCES;LIBS;INCLUDES;DEFINES" ${ARGN})
  add_executable(${name} EXCLUDE_FROM_ALL ${T_SOURCES} ${JPT_HOST64_MANIFEST})
  target_include_directories(${name} PRIVATE src/common ${T_INCLUDES})
  target_compile_options(${name} PRIVATE ${JPT_LINUX_COMPAT})
  if(T_TEST_WARNINGS_ONLY)
    foreach(src IN LISTS T_SOURCES)
      if(src MATCHES "^tests/")
        set_source_files_properties(${src} PROPERTIES COMPILE_OPTIONS "${JPT_LINUX_WARNINGS}")
      elseif(src MATCHES "^src/")
        if(WIN32)
          set_source_files_properties(${src} PROPERTIES COMPILE_OPTIONS "/W3")
        else()
          set_source_files_properties(${src} PROPERTIES COMPILE_OPTIONS "${JPT_LINUX_WARNINGS}")
        endif()
      endif()
    endforeach()
  else()
    target_compile_options(${name} PRIVATE ${JPT_LINUX_WARNINGS})
  endif()
  target_compile_definitions(${name} PRIVATE "JPT_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\"" ${T_DEFINES})
  target_link_libraries(${name} PRIVATE ${T_LIBS} ${JPT_LIBM})
  add_dependencies(jpt_linux_tests ${name})
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy"
                       WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
endfunction()
# A suite of the Windows AMD64 build only: tests/linux_suites.json lists it under windows_specific, tools/test.ps1 runs it.
function(jpt_windows_test name)
  jpt_linux_test(${name} ${ARGN})
endfunction()


jpt_linux_test(x64_tests SOURCES tests/x64_tests.c LIBS jpt_host64 INCLUDES tests)
if(WIN32)
  add_executable(trespasser_x64_probe EXCLUDE_FROM_ALL src/host64/probe_main.c ${CMAKE_SOURCE_DIR}/src/compat/win64/host64.manifest)
  target_link_libraries(trespasser_x64_probe PRIVATE jpt_host64)
  target_compile_options(trespasser_x64_probe PRIVATE ${JPT_LINUX_WARNINGS} ${JPT_LINUX_COMPAT})
  target_compile_definitions(trespasser_x64_probe PRIVATE TRESPASSER_DEFAULT_GAME_DIR="${CMAKE_SOURCE_DIR}/game")
endif()
jpt_linux_test(vpath_tests SOURCES tests/vpath_tests.c LIBS jpt_common_linux)
jpt_linux_test(level_session_tests SOURCES tests/level_session_tests.c LIBS jpt_common_linux)
jpt_linux_test(geometry_bridge_tests TEST_WARNINGS_ONLY
               SOURCES tests/geometry_bridge_tests.c src/host/geometry_guest.c src/host/continuous_3d.c src/host/host_policy.c src/host/override_registry.c
               src/host/stable_terrain.c src/host/terrain_native.c src/host/vertex_shade.c src/host/ddraw/d3d_translate.c src/host/resource_workers.c
               src/host/early_transparent.c src/host/mesh_draw.c
               LIBS jpt_common_linux jpt_profile_linux jpt_panel_model_linux Threads::Threads INCLUDES src/host src/vulkan ${PCRECOMP}/runtime/recomp32)
jpt_linux_test(launch_handoff_tests SOURCES tests/launch_handoff_tests.c LIBS jpt_common_linux)
add_subdirectory(cmake/squirrel ${CMAKE_BINARY_DIR}/squirrel)
jpt_linux_test(script_vm_tests SOURCES tests/script_vm_tests.cpp LIBS jpt_script)
jpt_linux_test(script_plan_tests SOURCES tests/script_plan_tests.cpp LIBS jpt_script_plan)
jpt_linux_test(script_session_tests SOURCES tests/script_session_tests.cpp LIBS jpt_script INCLUDES tests)
jpt_linux_test(script_save_tests SOURCES tests/script_save_tests.cpp LIBS jpt_script INCLUDES tests)
jpt_linux_test(script_bindings_tests SOURCES tests/script_bindings_tests.cpp LIBS jpt_script INCLUDES tests)
jpt_linux_test(script_instance_tests SOURCES tests/script_instance_tests.cpp LIBS jpt_script INCLUDES tests)
jpt_linux_test(script_input_tests SOURCES tests/script_input_tests.cpp LIBS jpt_script INCLUDES tests)
jpt_linux_test(script_draw_tests SOURCES tests/script_draw_tests.cpp LIBS jpt_script jpt_panel_linux INCLUDES tests src/host)
jpt_linux_test(script_player_tests SOURCES tests/script_player_tests.cpp LIBS jpt_script INCLUDES tests)
jpt_linux_test(script_console_tests SOURCES tests/script_console_tests.cpp LIBS jpt_script INCLUDES tests)
set_target_properties(script_vm_tests script_plan_tests script_session_tests script_save_tests script_bindings_tests script_instance_tests
                      script_input_tests script_draw_tests script_player_tests script_console_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
jpt_linux_test(endgame_tests SOURCES tests/endgame_tests.c src/common/jpt_endgame.c LIBS jpt_common_linux)
jpt_linux_test(ai_activities_tests SOURCES tests/ai_activities_tests.c src/host/ai_activities.c src/host/guest_regs.c src/host/host_code.c LIBS jpt_profile_linux
               INCLUDES src/host tests ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32 DEFINES RECOMP_MEM_BASE=${JPT_TEST_MEM_BASE} RECOMP_LOCAL_REGS)
jpt_linux_test(ai_extended_activities_tests SOURCES tests/ai_extended_activities_tests.c src/host/ai_activities.c src/host/guest_regs.c src/host/host_code.c LIBS jpt_profile_linux
               INCLUDES src/host tests ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32 DEFINES RECOMP_MEM_BASE=${JPT_TEST_MEM_BASE} RECOMP_LOCAL_REGS)
jpt_linux_test(ce_particles_tests SOURCES tests/ce_particles_tests.c src/host/ce_particles.c src/host/guest_regs.c LIBS jpt_profile_linux
               INCLUDES src/host tests ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32 DEFINES RECOMP_MEM_BASE=${JPT_TEST_MEM_BASE} RECOMP_LOCAL_REGS)
jpt_linux_test(level_actions_tests SOURCES tests/level_actions_tests.c src/host/level_actions.c src/host/level_actions_policy.c src/host/scene_scripts.c src/host/minimap.c src/host/level_session.c
               src/host/host_code.c LIBS jpt_profile_linux jpt_common_linux INCLUDES src/host tests ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32
               DEFINES RECOMP_MEM_BASE=${JPT_TEST_MEM_BASE} RECOMP_LOCAL_REGS)
jpt_linux_test(sync_tests SOURCES tests/sync_tests.c LIBS jpt_common_linux)
jpt_linux_test(port_tests SOURCES tests/port_tests.c LIBS jpt_common_linux)
jpt_linux_test(presentation_tests SOURCES tests/presentation_tests.c LIBS jpt_common_linux)
jpt_linux_test(guest_dep_tests SOURCES tests/guest_dep_tests.c LIBS jpt_common_linux)
jpt_linux_test(app_identity_tests SOURCES tests/app_identity_tests.c LIBS jpt_common_linux)
jpt_linux_test(reg_store_tests SOURCES tests/reg_store_tests.c LIBS jpt_common_linux)
jpt_linux_test(vulkan_policy_tests TEST_WARNINGS_ONLY SOURCES tests/vulkan_policy_tests.c LIBS jpt_vulkan_linux)
jpt_linux_test(vulkan_render_tests TEST_WARNINGS_ONLY SOURCES tests/vulkan_render_tests.c src/host/vertex_shade.c src/host/ddraw/d3d_translate.c src/host/terrain_native.c
  tests/terrain_activation.c src/host/stable_terrain.c
  LIBS jpt_vulkan_linux jpt_panel_model_linux jpt_profile_linux INCLUDES src/host tests ${PCRECOMP}/runtime/recomp32)
jpt_linux_test(audio_portable_tests SOURCES tests/audio_portable_tests.c ${AUDIO_DIR}/audio_policy.c ${AUDIO_DIR}/audio_mixer.c
  LIBS SDL3::SDL3-static INCLUDES ${AUDIO_DIR})
jpt_linux_test(audio_pacer_tests SOURCES tests/audio_pacer_tests.c ${AUDIO_DIR}/audio_pacer.c LIBS SDL3::SDL3-static INCLUDES ${AUDIO_DIR})
jpt_linux_test(audio_backend_tests SOURCES tests/audio_backend_tests.c ${AUDIO_DIR}/sdl_audio.c ${AUDIO_DIR}/audio_mixer.c
  ${AUDIO_DIR}/audio_policy.c ${AUDIO_DIR}/audio_pacer.c LIBS SDL3::SDL3-static INCLUDES ${AUDIO_DIR})
jpt_linux_test(dsound_compat_tests SOURCES tests/dsound_compat_tests.c ${JPT_AUDIO_CORE} LIBS SDL3::SDL3-static INCLUDES ${AUDIO_DIR})
jpt_linux_test(hammond_voiceover_tests SOURCES tests/hammond_voiceover_tests.c ${JPT_AUDIO_CORE} LIBS SDL3::SDL3-static
  INCLUDES ${AUDIO_DIR})
jpt_linux_test(smacker_tests SOURCES tests/smacker_tests.c ${JPT_SMACKER_PORTABLE_SOURCES} ${JPT_AUDIO_CORE}
  LIBS SDL3::SDL3-static INCLUDES ${AUDIO_DIR} src/host/video)
jpt_linux_test(smacker_ffmpeg_tests SOURCES tests/smacker_ffmpeg_tests.c ${JPT_SMACKER_PORTABLE_SOURCES} ${JPT_AUDIO_CORE}
  LIBS SDL3::SDL3-static INCLUDES ${AUDIO_DIR} src/host/video)
jpt_smacker_use_ffmpeg(smacker_ffmpeg_tests)
jpt_linux_test(menu_audio_tests SOURCES tests/menu_audio_tests.c src/host/menu_audio_policy.c src/common/jpt_hash.c
  INCLUDES src/host src/common)
jpt_linux_test(gamepad_tests SOURCES tests/gamepad_tests.c src/host/gamepad_policy.c src/host/pad_glyphs.c src/host/overlay_policy.c
  LIBS jpt_profile_linux INCLUDES src/host tests)
jpt_linux_test(menu_nav_tests SOURCES tests/menu_nav_tests.c src/host/gamepad_menu.c src/host/gamepad_policy.c
  src/host/frontend_layout.c LIBS jpt_profile_linux INCLUDES src/host tests ${PCRECOMP}/runtime/native32
  ${PCRECOMP}/runtime/recomp32 DEFINES RECOMP_MEM_BASE=${JPT_TEST_MEM_BASE} RECOMP_LOCAL_REGS)
jpt_linux_test(ce_tests SOURCES tests/ce_tests.c src/host/ce_policy.c src/host/ce_effects.c src/host/host_policy.c
  LIBS jpt_profile_linux INCLUDES src/host tests)
jpt_linux_test(input_context_tests SOURCES tests/input_context_tests.c src/host/guest_ui_model.c src/host/host_policy.c LIBS jpt_profile_linux INCLUDES src/host tests)
jpt_linux_test(hotkey_tests SOURCES tests/hotkey_tests.c src/host/host_policy.c LIBS jpt_profile_linux INCLUDES src/host tests)
jpt_linux_test(original_cheats_tests SOURCES tests/original_cheats_tests.c src/host/host_policy.c src/host/gamepad_policy.c src/host/console_cheats_policy.c
               LIBS jpt_profile_linux INCLUDES src/host tests)
jpt_linux_test(frame_metrics_tests SOURCES tests/frame_metrics_tests.c src/host/frame_metrics.c src/host/perf_sections.c INCLUDES src/host)
jpt_linux_test(render_queue_tests SOURCES tests/render_queue_tests.c src/host/frame_metrics.c src/host/perf_sections.c
  src/host/frame_pacing.c src/common/jpt_render_queue.c src/common/jpt_frame_pacer.c LIBS Threads::Threads INCLUDES src/host src/common)
jpt_linux_test(resource_tests SOURCES tests/resource_tests.c src/host/resource_workers.c
  src/host/frame_metrics.c src/host/perf_sections.c src/host/ddraw/d3d_translate.c src/common/jpt_worker_pool.c
  src/common/jpt_blob_cache.c src/common/jpt_render_queue.c ${JPT_FS_SOURCE} LIBS Threads::Threads ${JPT_LIBM} INCLUDES src/host src/common)
jpt_linux_test(active_ai_tests SOURCES tests/active_ai_tests.c src/host/active_ai_policy.c LIBS jpt_profile_linux INCLUDES src/host tests)

jpt_linux_test(profile_dispatch_tests SOURCES tests/profile_dispatch_tests.c LIBS jpt_profile_linux INCLUDES tests)
jpt_linux_test(linux_paths_tests SOURCES tests/linux_paths_tests.c LIBS jpt_linux_core)
jpt_linux_test(linux_startup_tests SOURCES tests/linux_startup_tests.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_hle_tests SOURCES tests/linux_hle_tests.c LIBS jpt_linux_core DEFINES ${JPT_RECOMP_DEFINES})
jpt_linux_test(linux_video_subtitle_tests SOURCES tests/linux_video_subtitle_tests.c LIBS jpt_linux_core)
jpt_linux_test(linux_overrides_tests SOURCES tests/linux_overrides_tests.c tests/linux_fake_text.c src/host/profiles/guest_gsub_tables.c
  LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_prompts_tests SOURCES tests/linux_prompts_tests.c tests/linux_fake_text.c tests/linux_fake_guest.c
  LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_panel_tests SOURCES tests/linux_panel_tests.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_frontend_tests SOURCES tests/linux_frontend_tests.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_hotkey_tests SOURCES tests/linux_hotkey_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_mouse_tests SOURCES tests/linux_mouse_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_cs_tests SOURCES tests/linux_cs_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_stream_tests SOURCES tests/linux_stream_tests.c LIBS jpt_linux_core)
jpt_linux_test(linux_save_files_tests SOURCES tests/linux_save_files_tests.c LIBS jpt_linux_core)
jpt_linux_test(texhw_tests SOURCES tests/texhw_tests.c LIBS jpt_common_linux)
jpt_linux_test(texture_simd_tests SOURCES tests/texture_simd_tests.c src/host/ddraw/d3d_translate.c src/host/resource_workers.c
  src/common/jpt_worker_pool.c LIBS Threads::Threads ${JPT_LIBM} INCLUDES src/host src/host/ddraw src/common)
jpt_linux_test(linux_level_abort_tests SOURCES tests/linux_level_abort_tests.c LIBS jpt_linux_core)
jpt_linux_test(linux_guest_ptr_tests SOURCES tests/linux_guest_ptr_tests.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_call_spine_tests SOURCES tests/linux_call_spine_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core)
jpt_linux_test(linux_profile_tests SOURCES tests/linux_profile_tests.c tests/linux_profile_guest.c LIBS jpt_linux_core INCLUDES tests)
if(NOT MSVC)
  # The gate builds at -O2; some warnings only appear at Release's -O3.
  add_library(jpt_profile_release_warnings OBJECT EXCLUDE_FROM_ALL src/linux/linux_guest_profile.c)
  target_compile_options(jpt_profile_release_warnings PRIVATE ${JPT_LINUX_WARNINGS} ${JPT_LINUX_COMPAT} -O3)
  target_link_libraries(jpt_profile_release_warnings PRIVATE jpt_linux_core)
  add_dependencies(linux_profile_tests jpt_profile_release_warnings)
endif()
jpt_linux_test(linux_memory_tests SOURCES tests/linux_memory_tests.c LIBS jpt_linux_core)
jpt_linux_test(linux_telemetry_tests SOURCES tests/linux_telemetry_tests.c LIBS jpt_linux_core)
jpt_linux_test(linux_user32_tests SOURCES tests/linux_user32_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_gdi_tests SOURCES tests/linux_gdi_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_ddraw_tests SOURCES tests/linux_ddraw_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(linux_display_tests SOURCES tests/linux_display_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests)
jpt_linux_test(sky_tests SOURCES tests/sky_tests.c LIBS jpt_common_linux INCLUDES src/host)
jpt_linux_test(minimap_terrain_tests SOURCES tests/minimap_terrain_tests.cpp launcher/level_guide.cpp LIBS jpt_panel_model_linux INCLUDES src/host src/common tests launcher)
set_target_properties(minimap_terrain_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
jpt_linux_test(linux_d3d_tests SOURCES tests/linux_d3d_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests src/host)
if(WIN32)
  jpt_windows_test(win64_timing_tests SOURCES tests/win64_timing_tests.c LIBS jpt_common_linux)
endif()
if(WIN32 AND JPT_LINUX_SDL_VIDEO)
  # The renderer on a WARP device with the test's offscreen presentation: no window, no swap chain, no host core.
  jpt_windows_test(d3d11_seam_tests SOURCES tests/d3d11_seam_tests.c tests/renderer_benchmark_d3d11_stubs.c
      tests/terrain_activation.c src/host/stable_terrain.c src/host/terrain_native.c
      src/host/ddraw/d3d11_renderer.c src/host/ddraw/d3d11_render_thread.c src/host/ddraw/d3d11_shaders.c
      src/host/ddraw/page_guard.c src/host/ddraw/page_arena.c src/host/ddraw/dd_common.c
      src/host/ddraw/d3d_translate.c src/host/ddraw/target_sync.c src/host/text_layer.c src/host/texture_gpu_policy.c src/host/vertex_shade.c
      src/host/ddraw/video_gpu.c src/host/video_layout.c src/host/ao_policy.c src/host/ce_effects.c src/host/host_policy.c src/host/frame_metrics.c src/host/resource_workers.c
    DEFINES JPT_TEST_TERRAIN_ACTIVATION
    LIBS jpt_assao_x64 jpt_common_linux jpt_panel_model_linux jpt_profile_linux user32 gdi32 d3d11 dxgi d3dcompiler dxguid
    INCLUDES tests src/host src/host/ddraw src/vulkan third_party/vulkan ${PCRECOMP}/runtime/recomp32)
endif()
jpt_linux_test(linux_present_tests SOURCES tests/linux_present_tests.c LIBS jpt_linux_core)
jpt_linux_test(linux_crash_tests SOURCES tests/linux_crash_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests)
if(JPT_LINUX_SDL_VIDEO)
  jpt_linux_test(linux_sdl_window_tests SOURCES tests/linux_sdl_window_tests.c LIBS jpt_linux_core)
  jpt_linux_test(linux_gamepad_tests SOURCES tests/linux_gamepad_tests.c tests/linux_fake_guest.c tests/linux_fake_text.c
    LIBS jpt_linux_core INCLUDES tests)
endif()
jpt_linux_test(linux_audio_stress_tests SOURCES tests/linux_audio_stress_tests.c tests/linux_fake_guest.c LIBS jpt_linux_core INCLUDES tests ${AUDIO_DIR})
set_source_files_properties(tests/linux_fake_guest.c tests/linux_profile_guest.c PROPERTIES COMPILE_OPTIONS "${JPT_NO_WARNINGS}")

# ---- the lifted guest, compiled for x86_64 -----------------------------------------------------------------------
if(JPT_LINUX_LIFTED)
  if(NOT EXISTS "${PCRECOMP}/runtime/recomp32/recomp_types.h")
    message(FATAL_ERROR "pcrecomp not found at ${PCRECOMP}: run `python3 tools/fetch_pcrecomp.py`")
  endif()
  jpt_unpack_lifts("${CMAKE_SOURCE_DIR}")
  add_library(jpt_lifted_objects OBJECT ${GEN_SOURCES})
  target_include_directories(jpt_lifted_objects PRIVATE ${PCRECOMP}/runtime/recomp32 src/common)
  target_compile_definitions(jpt_lifted_objects PRIVATE ${JPT_RECOMP_DEFINES} ${JPT_RECOMP_LIFTED_DEFINES} RECOMP_MEM_BASE=g_recomp_mem_base)
  target_compile_options(jpt_lifted_objects PRIVATE ${JPT_NO_WARNINGS} ${JPT_LINUX_GEN_OPT} ${JPT_LIFTED_INLINE_FLAG})
  # The lifted C reads one guest address as int and float, as the game's x86 code did: no type-based aliasing (clang-cl
  # has none by default).
  if(WIN32)
    target_compile_options(jpt_lifted_objects PRIVATE /FI${CMAKE_SOURCE_DIR}/src/host64/lifted_mem_base.h)
  else()
    target_compile_options(jpt_lifted_objects PRIVATE -fno-strict-aliasing -include ${CMAKE_SOURCE_DIR}/src/host64/lifted_mem_base.h)
  endif()
  if(JPT_LINUX_SANITIZE)
    target_compile_options(jpt_lifted_objects PRIVATE -fno-sanitize=all)
  endif()
  add_library(jpt_lifted_linux STATIC $<TARGET_OBJECTS:jpt_lifted_objects>)

  # The host kernels against the lifted functions they replace, as on x86 (CMakeLists.txt water_tests), in a guest window.
  set(JPT_WATER_COPIES)
  set(_spans "sub_0048F760;sub_00633720;sub_0055DD20;sub_0053A4A0;sub_0063DC60;sub_0063DA50;sub_0063F360;sub_0063F5E0;sub_00640FE0")
  # What the renderer's walk over the partitions calls for the kinds tests/scene_walk_cases.h builds.
  set(_walk "sub_0044CB60;sub_0046A140;sub_00472C00;sub_00477A40;sub_00477A70;sub_0048AFE0;sub_0048B040;sub_0049F540")
  string(APPEND _walk ";sub_004A3820;sub_004A38D0;sub_004A3A30;sub_004A3E20;sub_00485390;sub_004A7310;sub_004A7B10;sub_004CDF40")
  string(APPEND _walk ";sub_004D24E0;sub_0051D7E0;sub_00614AB0;sub_00614C00;sub_00614D90;sub_006154C0;sub_00630D20;sub_00631610")
  foreach(copy IN ITEMS "lifted_|sub_0060E3F0;sub_00638670;sub_00630D90;sub_00559240;sub_00519B20;${_spans}|water_lifted.c"
                        "lifted_alt_|sub_0060E3F0;sub_00638670;sub_00630D90;sub_00559240;${_spans}|water_lifted_alt.c"
                        "|sub_00626BA0;sub_00626B92;sub_0052B250;sub_0052B340;sub_0052B3B0;${_walk}|water_callees.c")
    string(REPLACE "|" "#" copy "${copy}")
    string(REGEX MATCH "^([^#]*)#([^#]*)#([^#]*)$" _ "${copy}")
    set(prefix "${CMAKE_MATCH_1}")
    set(functions "${CMAKE_MATCH_2}")
    set(out "${CMAKE_BINARY_DIR}/generated/${CMAKE_MATCH_3}")
    add_custom_command(OUTPUT ${out}
      COMMAND ${CMAKE_COMMAND} "-DGEN_DIR=${CMAKE_SOURCE_DIR}/src/recomp/gen" "-DLIFT_PREFIX=lift116_" "-DFUNCS=${functions}"
              "-DPREFIX=${prefix}" "-DOUT=${out}" -P "${CMAKE_SOURCE_DIR}/tools/extract_lifted.cmake"
      DEPENDS ${lift116_SOURCES} tools/extract_lifted.cmake
      VERBATIM)
    list(APPEND JPT_WATER_COPIES ${out})
  endforeach()
  # The stretches of lifted functions that src/host/lift_region_list.h replaces, each as a function of its own.
  set(JPT_REGION_COPIES)
  set(JPT_REGION_LIFTED)
  set(JPT_REGION_ALT)
  # address|function|end. Each is built twice, optimised as the guest is and without optimisation.
  foreach(copy IN ITEMS "0049FD3E|sub_0049FC80|0049FE4B"
                        "0053A6C9|sub_0053A680|0053A712"
                        "0055904E|sub_005588D0|00559195"
                        "0055B931|sub_0055B560|0055C17B"
                        "0055C933|sub_0055B560|0055CA83"
                        "0055CAC4|sub_0055B560|0055CC0D"
                        "0055DB7A|sub_0055D8B0|0055DCB4")
    string(REPLACE "|" ";" copy "${copy}")
    list(GET copy 0 from)
    list(GET copy 1 func)
    list(GET copy 2 to)
    foreach(kind IN ITEMS lifted lifted_alt)
      set(name "${kind}_region_${from}")
      set(out "${CMAKE_BINARY_DIR}/generated/${name}.c")
      add_custom_command(OUTPUT ${out}
        COMMAND ${CMAKE_COMMAND} "-DGEN_DIR=${CMAKE_SOURCE_DIR}/src/recomp/gen" "-DLIFT_PREFIX=lift116_" "-DFUNC=${func}"
                "-DFROM=${from}" "-DTO=${to}" "-DNAME=${name}" "-DOUT=${out}" -P "${CMAKE_SOURCE_DIR}/tools/extract_region.cmake"
        DEPENDS ${lift116_SOURCES} tools/extract_region.cmake
        VERBATIM)
      list(APPEND JPT_REGION_COPIES ${out})
      if(kind STREQUAL "lifted")
        list(APPEND JPT_REGION_LIFTED ${out})
      else()
        list(APPEND JPT_REGION_ALT ${out})
      endif()
    endforeach()
  endforeach()
  jpt_linux_test(water_tests SOURCES tests/water_tests.c src/host/water_kernels.c src/host/occlusion_kernel.c
                 src/host/polygon_submit.c src/host/vertex_shade.c src/host/bump_spans.c src/host/span_kernels.c src/host/render_bounds.c src/host/polygon_partition.c src/host/polygon_sort.c
                 src/host/lift_regions.c src/host/geometry_kernels.c src/host/scene_walk.c tests/plain_memory_fixture.c ${JPT_WATER_COPIES} ${JPT_REGION_COPIES}
                 LIBS jpt_profile_linux INCLUDES src/host tests ${PCRECOMP}/runtime/recomp32
                 DEFINES RECOMP_MEM_BASE=${JPT_TEST_MEM_BASE} WATER_QUICK_DEFAULT=1 ${JPT_RECOMP_DEFINES} "WATER_ALT_OPT=\"O0\"" "WATER_GEN_OPT=\"gen\""
                         "WATER_GAME_EXE=\"${CMAKE_SOURCE_DIR}/game/trespass.exe\"" WATER_SPAN_KERNELS
                         "WATER_GUEST_IMG=\"${CMAKE_SOURCE_DIR}/game/versions/en-116/guest.img\"")
  list(GET JPT_WATER_COPIES 0 _water_lifted)
  list(GET JPT_WATER_COPIES 1 _water_alt)
  list(GET JPT_WATER_COPIES 2 _water_callees)
  # The copies call their callees by name, which the generated sources declare in headers the copies leave out.
  set(_water_copy "${JPT_NO_WARNINGS};-Wno-implicit-function-declaration")
  if(NOT WIN32)
    list(APPEND _water_copy -fno-strict-aliasing)
  endif()
  set_source_files_properties(${_water_lifted} ${_water_callees} ${JPT_REGION_LIFTED} tests/plain_memory_fixture.c PROPERTIES COMPILE_OPTIONS "${_water_copy};${JPT_LINUX_GEN_OPT};${JPT_LIFTED_INLINE_FLAG}"
                              COMPILE_DEFINITIONS "${JPT_RECOMP_LIFTED_DEFINES}")
  if(MSVC)
    set(_water_alt_opt /Od)
  else()
    set(_water_alt_opt -O0)
  endif()
  set_source_files_properties(${_water_alt} ${JPT_REGION_ALT} PROPERTIES COMPILE_OPTIONS "${_water_copy};${_water_alt_opt}")

  # SDL's mouse buttons through user32 into the game's own CInput read and its input flush.
  if(JPT_LINUX_SDL_VIDEO)
    set(_hand_lifted "${CMAKE_BINARY_DIR}/generated/hand_input_lifted.c")
    add_custom_command(OUTPUT ${_hand_lifted}
      COMMAND ${CMAKE_COMMAND} "-DGEN_DIR=${CMAKE_SOURCE_DIR}/src/recomp/gen" "-DLIFT_PREFIX=lift116_" "-DFUNCS=sub_004131D0;sub_005F80B0"
              "-DPREFIX=lifted_" "-DOUT=${_hand_lifted}" -P "${CMAKE_SOURCE_DIR}/tools/extract_lifted.cmake"
      DEPENDS ${lift116_SOURCES} tools/extract_lifted.cmake
      VERBATIM)
    jpt_linux_test(linux_hand_input_tests SOURCES tests/linux_hand_input_tests.c tests/linux_fake_guest.c ${_hand_lifted}
                   LIBS jpt_linux_core INCLUDES tests)
    set_source_files_properties(${_hand_lifted} PROPERTIES COMPILE_OPTIONS "${_water_copy};${JPT_LINUX_GEN_OPT};${JPT_LIFTED_INLINE_FLAG}"
                                COMPILE_DEFINITIONS "${JPT_RECOMP_LIFTED_DEFINES}")
  endif()

  # The lifted guest with its Linux bindings and the bootstrap, one archive so the guest's references to the runtime
  # (jpt_linux_core) and the bindings' references to the lifted bodies resolve in either order.
  add_library(jpt_linux_guest STATIC $<TARGET_OBJECTS:jpt_lifted_objects> src/linux/linux_lift.c src/linux/linux_boot.c src/linux/linux_override_table.c
    src/host/profiles/guest_gsub_tables.c)
  target_compile_options(jpt_linux_guest PRIVATE ${JPT_LINUX_WARNINGS} ${JPT_LINUX_COMPAT})
  target_link_libraries(jpt_linux_guest PUBLIC jpt_linux_core)
  jpt_linux_test(linux_boot_tests SOURCES tests/linux_boot_tests.c LIBS jpt_linux_guest)
  jpt_linux_test(linux_shutdown_tests SOURCES tests/linux_shutdown_tests.c tests/linux_fake_guest.c LIBS jpt_linux_guest INCLUDES tests)
  jpt_linux_test(linux_module_tests SOURCES tests/linux_module_tests.c LIBS jpt_linux_guest)
  jpt_linux_test(linux_session_tests SOURCES tests/linux_session_tests.c LIBS jpt_linux_guest INCLUDES ${AUDIO_DIR})
  jpt_linux_test(linux_features_tests SOURCES tests/linux_features_tests.c LIBS jpt_linux_guest INCLUDES src/host)
  jpt_linux_test(linux_video_tests SOURCES tests/linux_video_tests.c LIBS jpt_linux_guest INCLUDES src/host/video src/host/audio)
endif()

# ---- the launcher ---------------------------------------------------------------------------------------------------
# The same sources as the Windows build (launcher/, config/launcher_deps.txt): TRG Launcher in an SDL3 window with an SDL
# renderer and Dear ImGui. Its file picker is zenity or kdialog and its folder buttons xdg-open (external/trg-launcher).
if(JPT_LINUX_LAUNCHER AND JPT_LINUX_SDL_VIDEO)
  set(JPT_TRG_DIR "${CMAKE_SOURCE_DIR}/external/trg-launcher")
  if(NOT EXISTS "${JPT_TRG_DIR}/include/trg/launcher.h" OR NOT EXISTS "${JPT_IMGUI_DIR}/imgui.h")
    message(FATAL_ERROR "launcher sources missing: run tools/build.ps1 once on Windows (config/launcher_deps.txt) or configure with -DJPT_LINUX_LAUNCHER=OFF")
  endif()
  add_library(trg_core_linux STATIC ${JPT_TRG_DIR}/src/settings.cpp ${JPT_TRG_DIR}/src/platform.cpp ${JPT_TRG_DIR}/src/download.cpp)
  target_include_directories(trg_core_linux PUBLIC ${JPT_TRG_DIR}/include)
  add_library(imgui_sdl_linux STATIC ${JPT_IMGUI_DIR}/backends/imgui_impl_sdl3.cpp ${JPT_IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
  target_link_libraries(imgui_sdl_linux PUBLIC jpt_imgui_linux SDL3::SDL3-static)
  add_library(trg_ui_linux STATIC ${JPT_TRG_DIR}/src/launcher.cpp ${JPT_TRG_DIR}/src/headers.cpp)
  target_link_libraries(trg_ui_linux PUBLIC trg_core_linux imgui_sdl_linux)
  set_target_properties(trg_core_linux imgui_sdl_linux trg_ui_linux PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
  target_compile_options(trg_core_linux PRIVATE ${JPT_NO_WARNINGS})
  target_compile_options(imgui_sdl_linux PRIVATE ${JPT_NO_WARNINGS} ${JPT_CXX_NO_RTTI})
  target_compile_options(trg_ui_linux PRIVATE ${JPT_NO_WARNINGS})

  file(GLOB JPT_PAGE_ICONS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/assets/launcher/icons/*.svg)
  list(SORT JPT_PAGE_ICONS)
  set(JPT_PAGE_ICON_LIST ${CMAKE_BINARY_DIR}/generated/page_icons.txt)
  file(CONFIGURE OUTPUT ${JPT_PAGE_ICON_LIST} CONTENT "${JPT_PAGE_ICONS}")
  set(JPT_PAGE_ICON_SOURCE ${CMAKE_BINARY_DIR}/generated/page_icon_data.cpp)
  add_custom_command(OUTPUT ${JPT_PAGE_ICON_SOURCE}
    COMMAND ${CMAKE_COMMAND} -DINPUT_LIST=${JPT_PAGE_ICON_LIST} -DOUTPUT=${JPT_PAGE_ICON_SOURCE} -DSYMBOL=kPageIconFiles
            -P ${CMAKE_SOURCE_DIR}/launcher/embed_files.cmake
    DEPENDS ${JPT_PAGE_ICON_LIST} ${JPT_PAGE_ICONS} ${CMAKE_SOURCE_DIR}/launcher/embed_files.cmake
    COMMENT "embedding the page icons")

  add_library(jpt_launcher_core_linux STATIC launcher/iso9660.cpp launcher/inflate.cpp launcher/is_cabinet.cpp launcher/game_files.cpp
    launcher/game_install.cpp launcher/settings.cpp launcher/system_info.cpp launcher/file_browser.cpp launcher/file_picker.cpp launcher/options.cpp launcher/header_art.cpp
    launcher/page_icons.cpp launcher/launcher_log.cpp launcher/user_data.cpp launcher/os_file.cpp launcher/pe_resources.cpp
    launcher/localization/ui_text.cpp launcher/http_post.cpp launcher/incident_client.cpp launcher/incident_report.cpp
    launcher/json_lite.cpp launcher/log_scrubber.cpp launcher/report_history.cpp launcher/process_probe.cpp
    launcher/localization/pt_br_ui_text.cpp ${JPT_PAGE_ICON_SOURCE})
  target_include_directories(jpt_launcher_core_linux PUBLIC launcher)
  target_link_libraries(jpt_launcher_core_linux PUBLIC jpt_common_linux jpt_script_plan jpt_vulkan_linux trg_core_linux)
  # The Bug Report's HTTPS: OpenSSL linked statically (WinHTTP on Windows), so the executable stays self-contained. Without
  # its development files (libssl-dev) a development build still compiles and the page reports the service as unreachable;
  # the executable then declares transport "none", the capability bug_report_https fails and the Linux gate refuses the
  # artifact. A Release build, or JPT_LINUX_REQUIRE_BUG_REPORT=ON, refuses to configure without it.
  option(JPT_LINUX_REQUIRE_BUG_REPORT "fail the configure when OpenSSL is missing (always for Release)" OFF)
  if(APPLE AND NOT DEFINED OPENSSL_ROOT_DIR)
    foreach(_jpt_ssl_dir /opt/homebrew/opt/openssl@3 /usr/local/opt/openssl@3)
      if(EXISTS "${_jpt_ssl_dir}/include/openssl/ssl.h")
        set(OPENSSL_ROOT_DIR "${_jpt_ssl_dir}")
        break()
      endif()
    endforeach()
  endif()
  set(OPENSSL_USE_STATIC_LIBS ON)
  if(NOT WIN32)
    find_package(OpenSSL COMPONENTS SSL Crypto)
  endif()
  if(WIN32)
    set(JPT_BUG_REPORT_TRANSPORT winhttp)
    target_link_libraries(jpt_launcher_core_linux PUBLIC winhttp bcrypt shell32 ole32 comdlg32)
  elseif(OpenSSL_FOUND)
    set(JPT_BUG_REPORT_TRANSPORT openssl)
    target_compile_definitions(jpt_launcher_core_linux PRIVATE JPT_HAVE_OPENSSL=1)
    target_compile_options(jpt_launcher_core_linux PRIVATE ${JPT_PREFIX_MAP}${OPENSSL_INCLUDE_DIR}=openssl)
    target_link_libraries(jpt_launcher_core_linux PUBLIC OpenSSL::SSL OpenSSL::Crypto ${CMAKE_DL_LIBS} Threads::Threads)
  else()
    set(JPT_BUG_REPORT_TRANSPORT none)
    if(CMAKE_BUILD_TYPE STREQUAL "Release" OR JPT_LINUX_REQUIRE_BUG_REPORT)
      message(FATAL_ERROR "the Bug Report needs OpenSSL (install libssl-dev, which ships the static libraries): a Release build never ships without it")
    endif()
    message(WARNING "OpenSSL was not found: the Bug Report cannot send in this build (development only; the Linux gate refuses it)")
  endif()
  target_compile_definitions(jpt_launcher_core_linux PRIVATE JPT_PORT_VERSION="${PROJECT_VERSION}")
  # The 7z decoder of the LZMA SDK (custom level packages).
  set(JPT_LZMA_SOURCES 7zArcIn.c 7zBuf.c 7zCrc.c 7zCrcOpt.c 7zDec.c 7zStream.c Bcj2.c Bra.c Bra86.c BraIA64.c CpuArch.c Delta.c Lzma2Dec.c LzmaDec.c)
  list(TRANSFORM JPT_LZMA_SOURCES PREPEND launcher/third_party/lzma/)
  add_library(jpt_lzma_linux STATIC ${JPT_LZMA_SOURCES})
  target_compile_options(jpt_lzma_linux PRIVATE ${JPT_NO_WARNINGS})
  set(JPT_ARCHIVE_SOURCES launcher/archive_reader.cpp launcher/archive_spool.cpp launcher/rar_blake2.cpp launcher/rar_ppm.cpp launcher/rar_reader.cpp launcher/rar_stream.cpp launcher/rar_unpack.cpp launcher/seven_zip_block.cpp)
  set(JPT_CUSTOM_LEVEL_SOURCES launcher/custom_levels.cpp launcher/level_analysis.cpp launcher/level_check.cpp launcher/level_corpus.cpp launcher/level_import_log.cpp launcher/level_ini.cpp launcher/level_limits.cpp launcher/level_link.cpp launcher/level_listing.cpp launcher/level_manifest.cpp
    launcher/level_picture.cpp launcher/level_readme.cpp launcher/level_settings.cpp launcher/level_guide.cpp)
  add_library(jpt_launcher_linux STATIC launcher/launcher.cpp launcher/disc_browser.cpp ${JPT_ARCHIVE_SOURCES} ${JPT_CUSTOM_LEVEL_SOURCES} launcher/custom_levels_page.cpp launcher/level_analyze_cli.cpp launcher/host.cpp launcher/incident_page.cpp launcher/my_reports_page.cpp
    launcher/update_config.cpp launcher/updater/github_release.cpp launcher/updater/json.cpp launcher/updater/sha256.cpp
    launcher/updater/third_party/miniz/miniz.c launcher/updater/update_controller.cpp launcher/updater/update_job.cpp
    launcher/updater/update_paths.cpp launcher/updater/update_platform.cpp launcher/updater/update_ui.cpp
    launcher/updater/update_zip.cpp launcher/updater/version.cpp)
  set_source_files_properties(launcher/updater/third_party/miniz/miniz.c PROPERTIES COMPILE_OPTIONS "${JPT_NO_WARNINGS}")
  target_include_directories(jpt_launcher_linux PRIVATE launcher ${CMAKE_BINARY_DIR}/generated)
  target_link_libraries(jpt_launcher_linux PUBLIC jpt_launcher_core_linux trg_ui_linux jpt_lzma_linux)
  target_compile_definitions(jpt_launcher_linux PRIVATE JPT_PORT_VERSION="${PROJECT_VERSION}")
  set_target_properties(jpt_launcher_core_linux jpt_launcher_linux PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  foreach(lib jpt_launcher_core_linux jpt_launcher_linux)
    target_compile_options(${lib} PRIVATE ${JPT_CXX_LAX_WARNINGS})
    target_compile_options(${lib} PRIVATE ${JPT_PREFIX_MAP}${CMAKE_SOURCE_DIR}=.)
  endforeach()
  set_source_files_properties(launcher/page_icons.cpp ${JPT_PAGE_ICON_SOURCE} PROPERTIES COMPILE_OPTIONS "${JPT_NO_WARNINGS}")
  target_link_options(jpt_launcher_linux PUBLIC ${JPT_STATIC_CXX_RUNTIME})

  jpt_linux_test(linux_launcher_tests SOURCES tests/linux_launcher_tests.cpp LIBS jpt_launcher_core_linux INCLUDES launcher)
  set_target_properties(linux_launcher_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

  jpt_linux_test(launcher_startup_tests SOURCES tests/launcher_startup_tests.cpp LIBS jpt_common_linux INCLUDES launcher)
  set_target_properties(launcher_startup_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

  jpt_linux_test(custom_level_tests SOURCES tests/custom_level_tests.cpp tests/custom_level_analysis_tests.cpp tests/level_check_tests.cpp tests/custom_level_listing_tests.cpp tests/custom_level_link_tests.cpp tests/custom_level_compat_tests.cpp tests/content_exclusion_tests.cpp ${JPT_ARCHIVE_SOURCES}
                 ${JPT_CUSTOM_LEVEL_SOURCES} src/host/tpa_merge.c launcher/updater/json.cpp launcher/updater/update_paths.cpp launcher/updater/update_zip.cpp launcher/updater/third_party/miniz/miniz.c
                 LIBS jpt_launcher_core_linux jpt_lzma_linux INCLUDES launcher src/host)
  set_target_properties(custom_level_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  jpt_linux_test(custom_level_session_tests SOURCES tests/custom_level_session_tests.cpp src/host/custom_level_guide.c src/host/minimap.c src/host/objective_policy.c src/host/compass_policy.c ${JPT_ARCHIVE_SOURCES} ${JPT_CUSTOM_LEVEL_SOURCES}
                 launcher/updater/json.cpp launcher/updater/update_paths.cpp launcher/updater/update_zip.cpp launcher/updater/third_party/miniz/miniz.c
                 LIBS jpt_launcher_core_linux jpt_script jpt_lzma_linux INCLUDES launcher src/host)
  set_target_properties(custom_level_session_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

  # The Bug Report page and the auto update: the same sources and the same tests as Windows (tests/bug_report_tests.cpp,
  # tests/update_tests.cpp, tests/update_network_tests.cpp); the update helper process is Windows only.
  add_library(jpt_updater_core_linux STATIC launcher/update_config.cpp launcher/updater/github_release.cpp
    launcher/updater/install_transaction.cpp launcher/updater/json.cpp launcher/updater/sha256.cpp launcher/updater/update_controller.cpp
    launcher/updater/update_job.cpp launcher/updater/update_paths.cpp launcher/updater/update_platform.cpp launcher/updater/update_zip.cpp
    launcher/updater/version.cpp launcher/updater/third_party/miniz/miniz.c)
  target_include_directories(jpt_updater_core_linux PUBLIC launcher ${CMAKE_BINARY_DIR}/generated)
  target_compile_definitions(jpt_updater_core_linux PRIVATE JPT_PORT_VERSION="${PROJECT_VERSION}")
  target_link_libraries(jpt_updater_core_linux PUBLIC trg_core_linux Threads::Threads)
  target_compile_options(jpt_updater_core_linux PRIVATE ${JPT_CXX_LAX_WARNINGS})
  set_target_properties(jpt_updater_core_linux PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  set_source_files_properties(launcher/updater/third_party/miniz/miniz.c PROPERTIES COMPILE_OPTIONS "${JPT_NO_WARNINGS}")
  jpt_linux_test(bug_report_tests SOURCES tests/bug_report_tests.cpp LIBS jpt_launcher_core_linux INCLUDES launcher
                 DEFINES JPT_PORT_VERSION="${PROJECT_VERSION}")
  jpt_linux_test(process_probe_tests SOURCES tests/process_probe_tests.cpp LIBS jpt_launcher_core_linux INCLUDES launcher)
  jpt_linux_test(update_tests SOURCES tests/update_tests.cpp LIBS jpt_updater_core_linux INCLUDES launcher
                 DEFINES JPT_UPDATER_SRC_DIR="${CMAKE_SOURCE_DIR}/launcher" JPT_PORT_VERSION="${PROJECT_VERSION}")
  jpt_linux_test(update_network_tests SOURCES tests/update_network_tests.cpp LIBS jpt_updater_core_linux INCLUDES launcher)
  set_target_properties(bug_report_tests process_probe_tests update_tests update_network_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

  # The images the launcher reads next to the executable (launcher/launcher.cpp: assets/launcher).
  set(JPT_LAUNCHER_ASSET_COPIES)
  foreach(asset header-art.png sponsor-heart.png)
    set(asset_source "${CMAKE_SOURCE_DIR}/assets/launcher/${asset}")
    set(asset_stamp "${CMAKE_BINARY_DIR}/launcher-assets/${asset}.stamp")
    add_custom_command(OUTPUT "${asset_stamp}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/bin/assets/launcher"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${asset_source}" "${CMAKE_BINARY_DIR}/bin/assets/launcher/${asset}"
      COMMAND ${CMAKE_COMMAND} -E touch "${asset_stamp}"
      DEPENDS "${asset_source}"
      VERBATIM)
    list(APPEND JPT_LAUNCHER_ASSET_COPIES "${asset_stamp}")
  endforeach()
  add_custom_target(jpt_launcher_assets DEPENDS ${JPT_LAUNCHER_ASSET_COPIES})
endif()

# ---- the executable ----------------------------------------------------------------------------------------------
find_program(JPT_PYTHON NAMES python3 python REQUIRED)
if(WIN32)
  set(JPT_BUILD_TARGET "windows-amd64")
elseif(APPLE)
  set(JPT_BUILD_TARGET "macos-${CMAKE_SYSTEM_PROCESSOR}")
else()
  set(JPT_BUILD_TARGET "linux-${CMAKE_SYSTEM_PROCESSOR}")
endif()
set(JPT_BUILD_INFO_DIR ${CMAKE_BINARY_DIR}/buildinfo)
add_custom_target(jpt_build_info
  COMMAND ${JPT_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/gen_build_info.py --out ${JPT_BUILD_INFO_DIR}/jpt_build_info.h
          --version ${PROJECT_VERSION} --compiler "${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}"
          --target "${JPT_BUILD_TARGET}" --config "${CMAKE_BUILD_TYPE}"
          --bug-report-transport "${JPT_BUG_REPORT_TRANSPORT}"
  BYPRODUCTS ${JPT_BUILD_INFO_DIR}/jpt_build_info.h
  VERBATIM)
if(WIN32)
  # The icon and version resources of the x86 program; the manifest is host64.manifest (UTF-8 code page).
  enable_language(RC)
  set_source_files_properties(src/trespasser_recomp.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/packaging/icons/app-icon.ico;${CMAKE_BINARY_DIR}/generated/jpt_version.h")
  set(JPT_HOST64_RESOURCES src/trespasser_recomp.rc ${JPT_HOST64_MANIFEST})
else()
  set(JPT_HOST64_RESOURCES "")
endif()
add_executable(trespasser_recomp WIN32 src/linux/linux_main.c src/linux/linux_selfcheck.c ${JPT_HOST64_RESOURCES})
add_dependencies(trespasser_recomp jpt_build_info)
jpt_smacker_use_ffmpeg(trespasser_recomp)
target_include_directories(trespasser_recomp PRIVATE ${JPT_BUILD_INFO_DIR})
target_compile_options(trespasser_recomp PRIVATE ${JPT_LINUX_WARNINGS} ${JPT_LINUX_COMPAT})
if(JPT_LINUX_LIFTED)
  target_compile_definitions(trespasser_recomp PRIVATE JPT_LINUX_GUEST=1)
  target_link_libraries(trespasser_recomp PRIVATE jpt_linux_guest)
else()
  target_link_libraries(trespasser_recomp PRIVATE jpt_linux_core)
endif()
if(JPT_LINUX_LAUNCHER AND JPT_LINUX_SDL_VIDEO)
  target_compile_definitions(trespasser_recomp PRIVATE JPT_LINUX_LAUNCHER=1)
  target_link_libraries(trespasser_recomp PRIVATE jpt_launcher_linux)
  add_dependencies(trespasser_recomp jpt_launcher_assets)
endif()
set_target_properties(trespasser_recomp PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
if(NOT APPLE)
  set_target_properties(trespasser_recomp PROPERTIES BUILD_RPATH "" INSTALL_RPATH "" SKIP_BUILD_RPATH ON)
endif()

if(WIN32)
  target_include_directories(trespasser_recomp PRIVATE ${CMAKE_BINARY_DIR}/generated)
  # The GUI subsystem entered through main(), as the x86 program. ASLR (high entropy) and DEP stay on: the guest's 4 GB
  # window is a reservation of its own, so the program itself relocates freely.
  target_link_options(trespasser_recomp PRIVATE /ENTRY:mainCRTStartup /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT
    "$<$<CONFIG:Release>:/INCREMENTAL:NO;/OPT:REF;/OPT:NOICF>")
  # Release: ThinLTO across the host libraries, as in the x86 Release; the lifted C keeps its per-file code generation.
  foreach(lto_target jpt_host64 jpt_common_linux jpt_vulkan_linux jpt_imgui_linux jpt_panel_model_linux jpt_panel_linux
                     jpt_profile_linux jpt_linux_core trg_core_linux imgui_sdl_linux trg_ui_linux jpt_launcher_core_linux
                     jpt_launcher_linux jpt_updater_core_linux trespasser_recomp)
    if(TARGET ${lto_target})
      target_compile_options(${lto_target} PRIVATE "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-flto=thin>")
    endif()
  endforeach()
  target_link_options(trespasser_recomp PRIVATE
    "$<$<CONFIG:Release>:/opt:lldlto=2;/opt:lldltojobs=4;/lldltocache:${CMAKE_BINARY_DIR}/lto-cache>")

  # Optional, off by default (the lifted C stays at TRESPASSER_GEN_OPT with per-file code generation).
  # JPT_LIFTED_LTO: ThinLTO across the 70+ lifted sources, so small callees inline across files; a Release link then reads all
  # of them (a long link), which is why it is a separate switch. Measure it against the default build before keeping it.
  option(JPT_LIFTED_LTO "Release: ThinLTO also for the lifted sources" OFF)
  if(JPT_LIFTED_LTO)
    target_compile_options(jpt_lifted_objects PRIVATE "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C>>:-flto=thin>")
    if(TARGET water_tests)
      target_compile_options(water_tests PRIVATE "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-flto=thin>")
    endif()
  endif()
  # JPT_PGO=generate builds the host and the lifted code instrumented; run it for the usual scenarios (tools/pgo.ps1 explains
  # the steps), merge the raw profiles with llvm-profdata, then JPT_PGO=use with JPT_PGO_PROFILE=<merged .profdata>.
  set(JPT_PGO "" CACHE STRING "Profile-guided optimisation: empty, generate or use")
  set(JPT_PGO_PROFILE "" CACHE FILEPATH "Merged .profdata read when JPT_PGO=use")
  if(JPT_PGO)
    set(_pgo_targets jpt_lifted_objects jpt_host64 jpt_common_linux jpt_profile_linux jpt_linux_core trespasser_recomp water_tests)
    if(JPT_PGO STREQUAL "generate")
      get_filename_component(_llvm_bin "${CMAKE_C_COMPILER}" DIRECTORY)
      file(GLOB _clang_versions "${_llvm_bin}/../lib/clang/[0-9]*")
      set(_profile_runtime "")
      foreach(_clang_version ${_clang_versions})
        if(EXISTS "${_clang_version}/lib/windows/clang_rt.profile-x86_64.lib")
          set(_profile_runtime "${_clang_version}/lib/windows/clang_rt.profile-x86_64.lib")
        endif()
      endforeach()
      if(NOT _profile_runtime)
        message(FATAL_ERROR "JPT_PGO=generate needs clang_rt.profile-x86_64.lib next to ${CMAKE_C_COMPILER}")
      endif()
      foreach(pgo_target ${_pgo_targets})
        if(TARGET ${pgo_target})
          target_compile_options(${pgo_target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:-fprofile-instr-generate>")
        endif()
      endforeach()
      target_link_libraries(trespasser_recomp PRIVATE "${_profile_runtime}")
      if(TARGET water_tests)
        target_link_libraries(water_tests PRIVATE "${_profile_runtime}")
      endif()
    elseif(JPT_PGO STREQUAL "use")
      if(NOT EXISTS "${JPT_PGO_PROFILE}")
        message(FATAL_ERROR "JPT_PGO=use needs JPT_PGO_PROFILE=<merged .profdata>")
      endif()
      foreach(pgo_target ${_pgo_targets})
        if(TARGET ${pgo_target})
          target_compile_options(${pgo_target} PRIVATE
            "$<$<COMPILE_LANGUAGE:C,CXX>:-fprofile-instr-use=${JPT_PGO_PROFILE};-Wno-profile-instr-unprofiled;-Wno-profile-instr-out-of-date>")
        endif()
      endforeach()
    else()
      message(FATAL_ERROR "JPT_PGO is empty, generate or use")
    endif()
  endif()
endif()
