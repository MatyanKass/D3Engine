include(embed_guides)
kinex_embed_guides(${CMAKE_CURRENT_BINARY_DIR}/kinex_guides_embedded.cpp
  basics         ${PROJECT_SOURCE_DIR}/skills/d3-basics/SKILL.md
  world-building ${PROJECT_SOURCE_DIR}/skills/d3-world-building/SKILL.md
  playtest       ${PROJECT_SOURCE_DIR}/skills/d3-playtest/SKILL.md
  mcp            ${PROJECT_SOURCE_DIR}/docs/mcp.md
  layers         ${PROJECT_SOURCE_DIR}/docs/2dplus-layers.md
  input          ${PROJECT_SOURCE_DIR}/docs/input.md
  ui             ${PROJECT_SOURCE_DIR}/docs/ui.md
  splash         ${PROJECT_SOURCE_DIR}/docs/splash.md
  scripting      ${PROJECT_SOURCE_DIR}/skills/d3-scripting/SKILL.md
  scripting-guide ${PROJECT_SOURCE_DIR}/docs/scripting.md
  audio          ${PROJECT_SOURCE_DIR}/docs/audio.md)

add_library(d3engine STATIC
  core/log.cpp
  core/detmath.cpp
  core/rng.cpp
  core/clock.cpp
  runtime/sim_pacer.cpp
  core/hash.cpp
  commands/schema.cpp
  commands/registry.cpp
  commands/journal.cpp
  commands/builtin.cpp
  commands/builtin_journal.cpp
  commands/builtin_scene.cpp
  commands/builtin_project.cpp
  commands/builtin_physics.cpp
  commands/builtin_physics_extra.cpp
  commands/builtin_physics3d.cpp
  cells/cell_sim.cpp
  cells/builtin_cells.cpp
  audio/audio_commands.cpp
  commands/builtin_layers.cpp
  commands/builtin_playtest.cpp
  script/script_common.cpp
  script/api_docs.cpp
  light2p/scene_bridge.cpp
  physics2d/backends.cpp
  physics3d/backends.cpp
  core/paths.cpp
  scene/components.cpp
  scene/entity.cpp
  scene/scene.cpp
  scene/layers.cpp
  scene/serialize_json.cpp
  scene/project.cpp
  scene/describe.cpp
  mcp/guide.cpp
  mcp/tools_from_registry.cpp
  mcp/server_stdio.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/kinex_guides_embedded.cpp
)
# ---- Input (keys, mouse, touch, gamepad, actions; input.* commands) ----
target_sources(d3engine PRIVATE input/input.cpp input/commands_input.cpp)
# ---- Text (SDF font atlas + layout; default font Inter, SIL OFL, embedded) ----
set(KINEX_FONT_CPP ${CMAKE_CURRENT_BINARY_DIR}/kinex_font_inter.cpp)
add_custom_command(
  OUTPUT ${KINEX_FONT_CPP}
  COMMAND ${CMAKE_COMMAND} -DIN=${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf -DOUT=${KINEX_FONT_CPP}
          -DSYMBOL=kInterRegular -DNS=d3::text -P ${PROJECT_SOURCE_DIR}/cmake/embed_binary.cmake
  DEPENDS ${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf ${PROJECT_SOURCE_DIR}/cmake/embed_binary.cmake
  COMMENT "Embedding the default font"
  VERBATIM)
target_sources(d3engine PRIVATE text/font.cpp ${KINEX_FONT_CPP} ui/ui.cpp ui/commands_ui.cpp)
# ---- "Made with Kinex" splash: settings + splash.* commands (drawing is in d3runtime) ----
target_sources(d3engine PRIVATE splash/splash.cpp splash/splash_commands.cpp)
target_include_directories(d3engine PRIVATE ${KINEX_STB_DIR})
target_include_directories(d3engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(d3engine PUBLIC nlohmann_json::nlohmann_json d3light2p)
d3_engine_flags(d3engine)
if(WIN32)
  target_link_libraries(d3engine PUBLIC shell32)
endif()
# Development fallback for project templates (an installed kinex uses <exe dir>/templates).
set_source_files_properties(core/paths.cpp PROPERTIES
  COMPILE_DEFINITIONS "KINEX_TEMPLATES_DIR=\"${PROJECT_SOURCE_DIR}/templates\"")

# ---- Runtime (task E4) ---------------------------------------------------------
# 2D physics backends. The engine core only knows IPhysics2D and the backend list
# (physics2d/backends.h); this library registers the backends built in.
add_library(d3physics2d STATIC physics2d/builtin_backends.cpp)
target_link_libraries(d3physics2d PUBLIC d3engine)
d3_engine_flags(d3physics2d)
if(KINEX_WITH_BOX2D)
  target_sources(d3physics2d PRIVATE physics2d/physics_box2d.cpp)
  target_link_libraries(d3physics2d PRIVATE box2d)
  target_compile_definitions(d3physics2d PRIVATE KINEX_HAS_BOX2D)
endif()
if(KINEX_WITH_D3PHYSICS)
  # D3 Physics (MatyanKass/D3Physics): its CMake must define the target `d3physics`.
  # The adapter physics2d/physics_d3.{h,cpp} is written at D3 Physics plan step 1.18;
  # contract and checklist: docs/physics-backend.md.
  if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/physics2d/physics_d3.cpp)
    message(FATAL_ERROR "KINEX_WITH_D3PHYSICS=ON but engine/physics2d/physics_d3.cpp (the IPhysics2D adapter) "
                        "does not exist yet; see docs/physics-backend.md")
  endif()
  if(NOT EXISTS ${KINEX_D3PHYSICS_DIR}/CMakeLists.txt)
    message(FATAL_ERROR "KINEX_D3PHYSICS_DIR='${KINEX_D3PHYSICS_DIR}' has no CMakeLists.txt (clone MatyanKass/D3Physics "
                        "there or pass -DKINEX_D3PHYSICS_DIR=<path>)")
  endif()
  add_subdirectory(${KINEX_D3PHYSICS_DIR} ${CMAKE_BINARY_DIR}/_d3physics EXCLUDE_FROM_ALL)
  target_sources(d3physics2d PRIVATE physics2d/physics_d3.cpp cells/cell_sim_d3.cpp)
  target_link_libraries(d3physics2d PRIVATE d3physics)
  target_compile_definitions(d3physics2d PRIVATE KINEX_HAS_D3PHYSICS)
endif()

# 3D physics backends, the same way (physics3d/backends.h). Empty without D3 Physics.
add_library(d3physics3d STATIC physics3d/builtin_backends.cpp)
target_link_libraries(d3physics3d PUBLIC d3engine)
d3_engine_flags(d3physics3d)
if(KINEX_WITH_D3PHYSICS)
  target_sources(d3physics3d PRIVATE physics3d/physics_d3.cpp physics3d/physics_d3_extra.cpp)
  target_link_libraries(d3physics3d PRIVATE d3physics)
  target_compile_definitions(d3physics3d PRIVATE KINEX_HAS_D3PHYSICS)
endif()

if(KINEX_WITH_LUAU)
  # Luau + JavaScript (QuickJS-ng) behind ScriptHost (script_common.cpp is in d3engine).
  add_library(d3script STATIC script/luau_vm.cpp script/js_vm.cpp script/script_host.cpp)
  target_link_libraries(d3script PUBLIC d3engine PRIVATE Luau.VM Luau.Compiler kinex_quickjs)
  d3_engine_flags(d3script)
  if(MSVC)  # JsVM::kMaxStackBytes (4 MB of JS recursion) needs more than the default 1 MB main stack
    target_link_options(d3script INTERFACE /STACK:8388608)
  endif()
endif()

if(KINEX_WITH_RENDER)
  # Vulkan context + VMA from D3Graphics (external/D3Graphics); only these two units are built.
  add_library(d3gfx_vk STATIC
    ${KINEX_D3GRAPHICS_DIR}/d3graphics/src/vk_context.cpp
    ${KINEX_D3GRAPHICS_DIR}/d3graphics/src/vma_impl.cpp)
  target_include_directories(d3gfx_vk PUBLIC ${KINEX_D3GRAPHICS_DIR}/d3graphics/include
                                             ${KINEX_D3GRAPHICS_DIR}/third_party/vma)
  target_link_libraries(d3gfx_vk PUBLIC Vulkan::Vulkan)
  if(MSVC)
    target_compile_options(d3gfx_vk PRIVATE /W0 /utf-8)
    target_compile_definitions(d3gfx_vk PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  endif()

  set(KINEX_SPV_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
  file(MAKE_DIRECTORY ${KINEX_SPV_DIR})
  set(KINEX_SPV_HEADERS)
  foreach(SH sprite.vert sprite.frag)
    string(REPLACE "." "_" VAR ${SH})
    set(OUT ${KINEX_SPV_DIR}/${VAR}.h)
    add_custom_command(
      OUTPUT ${OUT}
      COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.1 --vn ${VAR} -o ${OUT}
              ${CMAKE_CURRENT_SOURCE_DIR}/render2d/shaders/${SH}
      DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/render2d/shaders/${SH}
      COMMENT "SPIR-V ${SH}"
      VERBATIM)
    list(APPEND KINEX_SPV_HEADERS ${OUT})
  endforeach()

  # d3graphics2d (D3Graphics 2D light): optics + GPU renderer, its compute shaders.
  set(KINEX_G2D_SRC ${KINEX_D3GRAPHICS_DIR}/d3graphics2d/src/renderer2d.cpp)
  if(EXISTS ${KINEX_G2D_SRC})
    file(MAKE_DIRECTORY ${KINEX_SPV_DIR}/spv)
    set(KINEX_G2D_SPV)
    file(GLOB KINEX_G2D_GLSL ${KINEX_D3GRAPHICS_DIR}/shaders/g2d_*.glsl)
    foreach(SH g2d_trace.comp g2d_fold.comp g2d_mask.comp g2d_resolve.comp g2d_glow.comp g2d_wedge.comp
               g2d_scan.comp g2d_wfold.comp g2d_wedge.vert g2d_wedge.frag g2d_relief.comp g2d_bounce.comp)
      string(REPLACE "." "_" VAR ${SH})
      set(OUT ${KINEX_SPV_DIR}/spv/${VAR}.h)
      add_custom_command(
        OUTPUT ${OUT}
        COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.1 -I${KINEX_D3GRAPHICS_DIR}/shaders --vn ${VAR}
                -o ${OUT} ${KINEX_D3GRAPHICS_DIR}/shaders/${SH}
        DEPENDS ${KINEX_D3GRAPHICS_DIR}/shaders/${SH} ${KINEX_G2D_GLSL}
        COMMENT "SPIR-V ${SH}"
        VERBATIM)
      list(APPEND KINEX_G2D_SPV ${OUT})
    endforeach()
    add_library(d3g2d STATIC ${KINEX_D3GRAPHICS_DIR}/d3graphics2d/src/optics.cpp ${KINEX_G2D_SRC} ${KINEX_G2D_SPV})
    target_include_directories(d3g2d PUBLIC ${KINEX_D3GRAPHICS_DIR}/d3graphics2d/include
                                            ${KINEX_D3GRAPHICS_DIR}/d3core/include PRIVATE ${KINEX_SPV_DIR})
    target_link_libraries(d3g2d PUBLIC d3gfx_vk)
    if(MSVC)
      target_compile_options(d3g2d PRIVATE /W0 /utf-8)
      target_compile_definitions(d3g2d PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    endif()
  else()
    message(STATUS "Kinex: external/D3Graphics has no d3graphics2d renderer; 2D light uses the ray-path stand-in")
  endif()

  add_library(d3render2d STATIC render2d/render2d.cpp render2d/light2d_raypath.cpp render2d/image_io.cpp
              ${KINEX_SPV_HEADERS})
  if(TARGET d3g2d)
    target_sources(d3render2d PRIVATE render2d/light2d_g2d.cpp render2d/g2d_bridge.cpp)
    target_link_libraries(d3render2d PRIVATE d3g2d)
    target_compile_definitions(d3render2d PRIVATE KINEX_HAS_G2D)
  endif()
  target_include_directories(d3render2d PRIVATE ${KINEX_SPV_DIR} ${KINEX_D3GRAPHICS_DIR}/third_party/stb)
  target_link_libraries(d3render2d PUBLIC d3engine d3gfx_vk)
  d3_engine_flags(d3render2d)
  if(MSVC)  # third-party stb inside this unit
    set_source_files_properties(render2d/image_io.cpp PROPERTIES COMPILE_OPTIONS "/W0")
  endif()
endif()

if(KINEX_WITH_SDL3 AND KINEX_WITH_RENDER)
  add_library(d3platform STATIC platform/window_sdl.cpp)
  target_link_libraries(d3platform PUBLIC d3engine Vulkan::Vulkan PRIVATE SDL3::SDL3-static)
  d3_engine_flags(d3platform)
endif()

# ---- Audio (D3 Sound core port) -------------------------------------------------
# Not simulation: compiled with /fp:precise (the deterministic offline render only
# needs the same binary to give the same bits), no allocation on the audio thread.
add_library(d3audio STATIC audio/dsp.cpp audio/fdn.cpp audio/output_stage.cpp audio/clip.cpp audio/mixer.cpp
            audio/engine.cpp audio/stb_vorbis_impl.c)
target_link_libraries(d3audio PUBLIC d3engine)
target_include_directories(d3audio PRIVATE ${KINEX_STB_DIR})
if(MSVC)
  target_compile_options(d3audio PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8;/Zc:__cplusplus;/EHsc>"
                                         /fp:precise)
  target_compile_definitions(d3audio PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  set_source_files_properties(audio/stb_vorbis_impl.c PROPERTIES COMPILE_OPTIONS "/W0")
else()
  target_compile_options(d3audio PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra>")
  set_source_files_properties(audio/stb_vorbis_impl.c PROPERTIES COMPILE_OPTIONS "-w")
endif()
if(KINEX_WITH_SDL3)
  target_link_libraries(d3audio PRIVATE SDL3::SDL3-static)
  target_compile_definitions(d3audio PRIVATE KINEX_AUDIO_SDL)
endif()

if(KINEX_WITH_LUAU)  # the simulation: physics + scripts + sound, no renderer
  add_library(d3sim STATIC runtime/sim.cpp runtime/report3d.cpp)
  target_link_libraries(d3sim PUBLIC d3engine d3physics2d d3physics3d d3script d3audio)
  d3_engine_flags(d3sim)
endif()

if(KINEX_WITH_LUAU AND KINEX_WITH_RENDER)
  add_library(d3runtime STATIC ui/ui_draw.cpp splash/splash_draw.cpp runtime/world.cpp runtime/shot.cpp runtime/mcp_runtime.cpp)
  target_link_libraries(d3runtime PUBLIC d3sim d3engine d3physics2d d3script d3render2d d3audio)
  d3_engine_flags(d3runtime)
endif()

# ---- 2D+ light, CPU reference (spec 4.15) -------------------------------------
# Pure library: no scene, no renderer, no GPU. Builds everywhere.
add_library(d3light2p STATIC light2p/light2p.cpp)
target_include_directories(d3light2p PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
d3_engine_flags(d3light2p)
find_package(Threads REQUIRED)
target_link_libraries(d3light2p PUBLIC Threads::Threads)
