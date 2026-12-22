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

# A tag can be moved; a commit cannot. Dependencies are fetched by tag (shallow, small)
# and then checked against the commit that tag had when it was pinned. A local mirror
# (FETCHCONTENT_SOURCE_DIR_<NAME>) that is not a git checkout is accepted with a note.
find_package(Git QUIET)
function(kinex_verify_dep name source_dir expected)
  if(NOT GIT_FOUND OR NOT EXISTS "${source_dir}/.git")
    message(STATUS "Kinex: ${name} at ${source_dir} is not a git checkout; pinned commit not verified")
    return()
  endif()
  execute_process(COMMAND ${GIT_EXECUTABLE} -C "${source_dir}" rev-parse HEAD
                  OUTPUT_VARIABLE actual OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Kinex: ${name} is at commit '${actual}', expected ${expected}. "
                        "The tag moved or the mirror is a different version; update cmake/deps.cmake on purpose.")
  endif()
endfunction()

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
  kinex_verify_dep(doctest "${doctest_SOURCE_DIR}" ae7a13539fb71f270b87eb2e874fbac80bc8dda2)
  set(CMAKE_POLICY_VERSION_MINIMUM "${_kinex_saved_pvm}")
endif()

# stb (public domain / MIT): stb_truetype for text (engine/text), stb_vorbis for Ogg (engine/audio). Header-only, pinned by
# commit (stb has no release tags); local mirror: FETCHCONTENT_SOURCE_DIR_STB.
FetchContent_Declare(stb
  GIT_REPOSITORY https://github.com/nothings/stb.git
  GIT_TAG 6b5799bae8a1fe3792691ef4b72ae26434c3e799)
FetchContent_MakeAvailable(stb)
kinex_verify_dep(stb "${stb_SOURCE_DIR}" 6b5799bae8a1fe3792691ef4b72ae26434c3e799)
set(KINEX_STB_DIR "${stb_SOURCE_DIR}")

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
  kinex_verify_dep(SDL3 "${sdl3_SOURCE_DIR}" 7f3ae3d57459e59943a4ecfefc8f6277ec6bf540)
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
  kinex_verify_dep(box2d "${box2d_SOURCE_DIR}" 8c661469c9507d3ad6fbd2fea3f1aa71669c2fe3)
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
  kinex_verify_dep(luau "${luau_SOURCE_DIR}" 3d91c9d5c280c95bfc4be63aac46012cf861d394)
  # Script arithmetic is part of the deterministic simulation (spec 4.11): the VM
  # and the compiler (constant folding) get the engine's floating-point rules.
  foreach(_luau_target Luau.VM Luau.Compiler)
    if(TARGET ${_luau_target})
      d3_deterministic_fp(${_luau_target})
    endif()
  endforeach()
endif()

if(KINEX_WITH_LUAU)
  # QuickJS-ng v0.18.0 (MIT) — JavaScript (ES2023) scripts next to Luau (engine/script/js_vm.*).
  # Only the engine is built (quickjs.c, libregexp, libunicode, dtoa): quickjs-libc, which
  # holds the `std`/`os` modules (files, processes, timers), is never compiled in.
  FetchContent_Declare(quickjs
    GIT_REPOSITORY https://github.com/quickjs-ng/quickjs.git
    GIT_TAG v0.18.0
    GIT_SHALLOW ON
    SOURCE_SUBDIR _kinex_no_cmake)  # do not run its CMakeLists (qjs, libc, global flags)
  FetchContent_MakeAvailable(quickjs)
  kinex_verify_dep(quickjs "${quickjs_SOURCE_DIR}" d7215b0ad3fc2c562e8317fd9bca058fd4863804)
  add_library(kinex_quickjs STATIC
    ${quickjs_SOURCE_DIR}/quickjs.c ${quickjs_SOURCE_DIR}/libregexp.c
    ${quickjs_SOURCE_DIR}/libunicode.c ${quickjs_SOURCE_DIR}/dtoa.c)
  target_include_directories(kinex_quickjs SYSTEM PUBLIC ${quickjs_SOURCE_DIR})
  set_target_properties(kinex_quickjs PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS ON)
  target_compile_definitions(kinex_quickjs PRIVATE QUICKJS_NG_BUILD _GNU_SOURCE)
  if(WIN32)
    target_compile_definitions(kinex_quickjs PRIVATE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0601)
  else()
    target_link_libraries(kinex_quickjs PUBLIC m)
  endif()
  if(MSVC)
    target_compile_options(kinex_quickjs PRIVATE /W0 /experimental:c11atomics)
  else()
    target_compile_options(kinex_quickjs PRIVATE -w)
  endif()
  # Script arithmetic is simulation (spec 4.11): same floating-point rules as Luau.
  d3_deterministic_fp(kinex_quickjs)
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
