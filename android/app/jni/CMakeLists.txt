# Android native build: libmain.so = Kinex CLI (`kinex run`) + engine + SDL3 (static), loaded by SDLActivity.
cmake_minimum_required(VERSION 3.25)
project(KinexAndroid LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT KINEX_ROOT)
  get_filename_component(KINEX_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
endif()

set(KINEX_BUILD_TESTS OFF CACHE BOOL "" FORCE)
# Engine targets only; the desktop `kinex` executable is excluded from the default build.
add_subdirectory(${KINEX_ROOT} kinex EXCLUDE_FROM_ALL)

add_library(main SHARED
  ${KINEX_ROOT}/apps/kinex/main.cpp
  ${KINEX_ROOT}/apps/kinex/runtime.cpp
  kinex_android.cpp)
# The CLI's main() becomes kinex_cli_main(); SDL calls SDL_main (kinex_android.cpp).
set_source_files_properties(${KINEX_ROOT}/apps/kinex/main.cpp PROPERTIES COMPILE_DEFINITIONS "main=kinex_cli_main")
target_include_directories(main PRIVATE ${KINEX_ROOT}/apps/kinex)
target_compile_definitions(main PRIVATE KINEX_HAS_RUNTIME)
target_link_libraries(main PRIVATE d3engine d3physics2d d3runtime d3platform SDL3::SDL3-static android log)
d3_engine_flags(main)
target_link_options(main PRIVATE -Wl,--no-undefined -Wl,-z,max-page-size=16384)
