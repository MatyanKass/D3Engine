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

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(flags)
include(deps)

add_subdirectory(engine)
add_subdirectory(apps/kinex)

if(KINEX_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
