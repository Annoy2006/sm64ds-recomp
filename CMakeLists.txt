cmake_minimum_required(VERSION 3.20)
project(sm64ds_recomp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

if(MSVC)
  add_compile_options(/W4)
else()
  add_compile_options(-Wall -Wextra)
endif()

# Header-only interface of the runtime that generated code includes.
add_library(recomp_headers INTERFACE)
target_include_directories(recomp_headers INTERFACE runtime/include)

# The runtime: memory map, hardware, dispatcher. "core" leaves out the BIOS (recomp::swi), which the
# differential test harness replaces with its own convention.
add_library(recomp_runtime_core STATIC
  runtime/src/analog.cpp
  runtime/src/camera_stick.cpp
  runtime/src/challenge.cpp
  runtime/src/arm7.cpp
  runtime/src/card.cpp
  runtime/src/config_json.cpp
  runtime/src/crash.cpp
  runtime/src/coroutine_posix.cpp
  runtime/src/coroutine_win.cpp
  runtime/src/cpu.cpp
  runtime/src/dispatch.cpp
  runtime/src/dma.cpp
  runtime/src/game.cpp
  runtime/src/frontend_sdl.cpp
  runtime/src/gpu2d.cpp
  runtime/src/gpu3d.cpp
  runtime/src/input.cpp
  runtime/src/io.cpp
  runtime/src/irq.cpp
  runtime/src/log.cpp
  runtime/src/math.cpp
  runtime/src/memory.cpp
  runtime/src/png.cpp
  runtime/src/png_codec.cpp
  runtime/src/pxi.cpp
  runtime/src/render3d.cpp
  runtime/src/render3d_gl.cpp
  runtime/src/rom.cpp
  runtime/src/rom_files.cpp
  runtime/src/snd_driver.cpp
  runtime/src/spu.cpp
  runtime/src/texture_pack.cpp
  runtime/src/model_pack.cpp
  runtime/src/top_view.cpp
  runtime/src/runtime.cpp
  runtime/src/scene.cpp
  runtime/src/sched.cpp
  runtime/src/settings.cpp
  runtime/src/threads.cpp
  runtime/src/timers.cpp
  runtime/src/workers.cpp)
target_include_directories(recomp_runtime_core PUBLIC runtime/include PRIVATE runtime/src)
# The window (runtime/src/frontend_sdl.cpp) with SDL3 if it is found (-DSDL3_DIR=.../lib/cmake/SDL3);
# without it the runtime builds and runs, but has no window.
find_package(SDL3 CONFIG QUIET)
if(SDL3_FOUND)
  message(STATUS "SDL3 ${SDL3_VERSION}: the runtime gets a window")
  target_compile_definitions(recomp_runtime_core PUBLIC RECOMP_HAVE_SDL3)
  target_link_libraries(recomp_runtime_core PUBLIC SDL3::SDL3)
else()
  message(STATUS "SDL3 not found: the runtime has no window")
endif()

add_library(recomp_runtime STATIC runtime/src/bios.cpp)
target_include_directories(recomp_runtime PRIVATE runtime/src)
target_link_libraries(recomp_runtime PUBLIC recomp_runtime_core)

add_executable(runtime_tests tests/runtime/main.cpp tests/runtime/fixtures.cpp tests/runtime/memory_test.cpp
  tests/runtime/hw_test.cpp tests/runtime/bios_test.cpp tests/runtime/gpu2d_test.cpp tests/runtime/gpu3d_test.cpp
  tests/runtime/frontend_test.cpp tests/runtime/rom_files_test.cpp tests/runtime/sound_test.cpp
  tests/runtime/hires_test.cpp tests/runtime/wide_test.cpp tests/runtime/analog_test.cpp
  tests/runtime/camera_test.cpp
  tests/runtime/zoom_test.cpp tests/runtime/texture_pack_test.cpp tests/runtime/model_pack_test.cpp
  tests/runtime/top_view_test.cpp tests/runtime/config_json_test.cpp tests/runtime/challenge_test.cpp)
target_include_directories(runtime_tests PRIVATE runtime/src)
target_link_libraries(runtime_tests PRIVATE recomp_runtime)

# The graphics card's 3D renderer against the processor's, in an OpenGL context without a window (EGL;
# Mesa's llvmpipe where there is no graphics card). Only where EGL is installed.
find_path(EGL_INCLUDE_DIR EGL/egl.h)
find_library(EGL_LIBRARY EGL)
if(EGL_INCLUDE_DIR AND EGL_LIBRARY)
  add_executable(render3d_gl_test tests/runtime/render3d_gl_test.cpp)
  target_include_directories(render3d_gl_test PRIVATE runtime/src ${EGL_INCLUDE_DIR})
  target_link_libraries(render3d_gl_test PRIVATE recomp_runtime ${EGL_LIBRARY})
endif()

# The recompiler: a library (also linked into the launcher) and a command-line tool.
add_library(recomp_lib STATIC
  tools/recomp/config.cpp
  tools/recomp/yaml.cpp
  tools/recomp/program.cpp
  tools/recomp/analysis.cpp
  tools/recomp/emitter.cpp
  tools/recomp/arm.cpp
  tools/recomp/thumb.cpp)
target_include_directories(recomp_lib PUBLIC tools/recomp)

add_executable(recomp tools/recomp/main.cpp)
target_link_libraries(recomp PRIVATE recomp_lib)

# The picture export (textures, models, 2D graphics from the user's own extracted ROM), in the launcher.
add_library(assets_lib STATIC tools/assets/lz.cpp tools/assets/bmd.cpp tools/assets/narc.cpp tools/assets/mesh.cpp tools/assets/replace.cpp tools/assets/export.cpp runtime/src/png_codec.cpp)
target_include_directories(assets_lib PUBLIC tools/assets tools/common PRIVATE runtime/src)
add_executable(assets_test tests/runtime/main.cpp tests/assets/assets_test.cpp)
target_include_directories(assets_test PRIVATE tests/runtime runtime/src)
target_link_libraries(assets_test PRIVATE assets_lib)

# The launcher (SM64DS-Recomp.exe): asks for the ROM, extracts it with dsd, checks the configuration,
# recompiles and writes a report.
if(WIN32)
  set(LAUNCHER_PLATFORM tools/launcher/platform_win.cpp)
else()
  set(LAUNCHER_PLATFORM tools/launcher/platform_posix.cpp)
endif()
add_executable(sha256_test tests/launcher/sha256_test.cpp tools/launcher/sha256.cpp)
target_include_directories(sha256_test PRIVATE tools/launcher)
add_executable(files_test tests/launcher/files_test.cpp tools/launcher/files.cpp)
target_include_directories(files_test PRIVATE tools/launcher tools/common)
add_executable(launcher tools/launcher/main.cpp tools/launcher/rom_info.cpp tools/launcher/build_game.cpp
  tools/launcher/files.cpp tools/launcher/sha256.cpp runtime/src/config_json.cpp ${LAUNCHER_PLATFORM})
set_target_properties(launcher PROPERTIES OUTPUT_NAME SM64DS-Recomp)
target_include_directories(launcher PRIVATE tools/common runtime/src)
target_link_libraries(launcher PRIVATE recomp_lib assets_lib)
if(WIN32)
  target_link_libraries(launcher PRIVATE comdlg32 shell32 ole32)
  if(MINGW)
    target_link_options(launcher PRIVATE -static)  # one exe without MinGW runtime DLLs
  endif()
endif()
