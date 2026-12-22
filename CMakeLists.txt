# Kinex (D3 Engine) — top-level build.
cmake_minimum_required(VERSION 3.25)
project(Kinex VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(KINEX_BUILD_TESTS "Build Kinex unit tests" ON)
# Runtime: window (SDL3), Vulkan 2D renderer (D3Graphics submodule), Box2D v3, Luau.
option(KINEX_WITH_SDL3   "Fetch and use SDL3 (window/input)" ON)
option(KINEX_WITH_BOX2D  "Fetch and use Box2D v3 (2D physics)" ON)
option(KINEX_WITH_LUAU   "Fetch and use Luau (scripting)" ON)
option(KINEX_WITH_RENDER "Vulkan 2D renderer (needs the Vulkan SDK and external/D3Graphics)" ON)
# D3 Physics as a second 2D physics backend ("physics_backend": "d3physics" in kinex.project.json).
option(KINEX_WITH_D3PHYSICS "Build the D3 Physics backend from KINEX_D3PHYSICS_DIR" OFF)
option(KINEX_WITH_D3SOUND "Build the D3 Sound audio backend from KINEX_D3SOUND_DIR" OFF)
set(KINEX_D3SOUND_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/D3Sound/native" CACHE PATH
    "The native folder of a checkout of MatyanKass/D3Sound (used only with KINEX_WITH_D3SOUND)")
set(KINEX_D3PHYSICS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/D3Physics" CACHE PATH
    "Source folder of MatyanKass/D3Physics (submodule or local clone)")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(flags)
include(deps)

add_subdirectory(engine)
add_subdirectory(apps/kinex)
add_subdirectory(apps/light2p)

if(KINEX_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
