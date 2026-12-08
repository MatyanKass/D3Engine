# Third-party dependencies — FetchContent only, exact versions.
include(FetchContent)
set(FETCHCONTENT_QUIET ON)

# nlohmann/json v3.11.3 (MIT) — release tarball.
FetchContent_Declare(nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
  DOWNLOAD_EXTRACT_TIMESTAMP ON)
set(JSON_BuildTests OFF CACHE INTERNAL "")
set(JSON_Install OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(nlohmann_json)

if(KINEX_BUILD_TESTS)
  # doctest v2.4.11 (MIT).
  FetchContent_Declare(doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG v2.4.11
    GIT_SHALLOW ON)
  set(DOCTEST_NO_INSTALL ON CACHE INTERNAL "")
  # doctest 2.4.11 declares cmake_minimum_required(3.0); CMake 4 needs this shim.
  set(_kinex_saved_pvm "${CMAKE_POLICY_VERSION_MINIMUM}")
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
  FetchContent_MakeAvailable(doctest)
  set(CMAKE_POLICY_VERSION_MINIMUM "${_kinex_saved_pvm}")
endif()

# --- Runtime (task E4) ----------------------------------------------------------
# Tags verified with `git ls-remote` on 2026-12-03.
if(KINEX_WITH_SDL3)
  # SDL 3.2.28 (zlib). Static, no test library.
  FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-3.2.28
    GIT_SHALLOW ON)
  set(SDL_SHARED OFF CACHE INTERNAL "")
  set(SDL_STATIC ON CACHE INTERNAL "")
  set(SDL_TEST_LIBRARY OFF CACHE INTERNAL "")
  set(SDL_TESTS OFF CACHE INTERNAL "")
  set(SDL_EXAMPLES OFF CACHE INTERNAL "")
  set(SDL_INSTALL OFF CACHE INTERNAL "")
  FetchContent_MakeAvailable(SDL3)
endif()

if(KINEX_WITH_BOX2D)
  # Box2D v3.1.1 (MIT).
  FetchContent_Declare(box2d
    GIT_REPOSITORY https://github.com/erincatto/box2d.git
    GIT_TAG v3.1.1
    GIT_SHALLOW ON)
  set(BOX2D_SAMPLES OFF CACHE INTERNAL "")
  set(BOX2D_BENCHMARKS OFF CACHE INTERNAL "")
  set(BOX2D_DOCS OFF CACHE INTERNAL "")
  set(BOX2D_UNIT_TESTS OFF CACHE INTERNAL "")
  set(BOX2D_VALIDATE OFF CACHE INTERNAL "")
  FetchContent_MakeAvailable(box2d)
endif()

if(KINEX_WITH_LUAU)
  # Luau 0.748 (MIT) — latest release on 2026-12-03.
  FetchContent_Declare(luau
    GIT_REPOSITORY https://github.com/luau-lang/luau.git
    GIT_TAG 0.748
    GIT_SHALLOW ON)
  set(LUAU_BUILD_CLI OFF CACHE INTERNAL "")
  set(LUAU_BUILD_TESTS OFF CACHE INTERNAL "")
  set(LUAU_BUILD_WEB OFF CACHE INTERNAL "")
  FetchContent_MakeAvailable(luau)
  # Script arithmetic is part of the deterministic simulation (spec 4.11): the VM
  # and the compiler (constant folding) get the engine's floating-point rules.
  foreach(_luau_target Luau.VM Luau.Compiler)
    if(TARGET ${_luau_target})
      d3_deterministic_fp(${_luau_target})
    endif()
  endforeach()
endif()

if(KINEX_WITH_RENDER)
  find_package(Vulkan REQUIRED)
  find_program(GLSLANG_VALIDATOR NAMES glslangValidator HINTS "$ENV{VULKAN_SDK}/bin" "$ENV{VULKAN_SDK}/Bin"
               "C:/VulkanSDK/1.4.363.0/Bin")
  if(NOT GLSLANG_VALIDATOR)
    message(FATAL_ERROR "glslangValidator not found (install the Vulkan SDK)")
  endif()
  set(KINEX_D3GRAPHICS_DIR "${PROJECT_SOURCE_DIR}/external/D3Graphics")
  if(NOT EXISTS "${KINEX_D3GRAPHICS_DIR}/d3graphics/src/vk_context.cpp")
    message(FATAL_ERROR "external/D3Graphics is missing: run `git submodule update --init`")
  endif()
endif()
