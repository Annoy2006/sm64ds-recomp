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

# The launcher (SM64DS-Recomp.exe): asks for the ROM, extracts it with dsd, checks the configuration,
# recompiles and writes a report.
if(WIN32)
  set(LAUNCHER_PLATFORM tools/launcher/platform_win.cpp)
else()
  set(LAUNCHER_PLATFORM tools/launcher/platform_posix.cpp)
endif()
add_executable(launcher tools/launcher/main.cpp tools/launcher/rom_info.cpp ${LAUNCHER_PLATFORM})
set_target_properties(launcher PROPERTIES OUTPUT_NAME SM64DS-Recomp)
target_link_libraries(launcher PRIVATE recomp_lib)
if(WIN32)
  target_link_libraries(launcher PRIVATE comdlg32 shell32 ole32)
  if(MINGW)
    target_link_options(launcher PRIVATE -static)  # one exe without MinGW runtime DLLs
  endif()
endif()
