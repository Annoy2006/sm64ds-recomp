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

# The recompiler.
add_executable(recomp
  tools/recomp/main.cpp
  tools/recomp/config.cpp
  tools/recomp/yaml.cpp
  tools/recomp/program.cpp
  tools/recomp/analysis.cpp
  tools/recomp/emitter.cpp
  tools/recomp/arm.cpp
  tools/recomp/thumb.cpp)
