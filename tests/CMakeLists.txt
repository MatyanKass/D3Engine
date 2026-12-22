include(${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake)

add_library(kinex_test_main STATIC test_main.cpp)
target_link_libraries(kinex_test_main PUBLIC doctest::doctest)
if(MSVC)
  target_compile_options(kinex_test_main PRIVATE /wd5285)
endif()

function(kinex_add_test name)
  add_executable(${name} ${ARGN})
  d3_engine_flags(${name})
  target_link_libraries(${name} PRIVATE kinex_test_main d3engine)
  target_compile_definitions(${name} PRIVATE KINEX_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
  if(MSVC)
    target_compile_options(${name} PRIVATE /wd5285)  # doctest.h specializes std::tuple
  endif()
  # GPU tests that enable the validation layer also get synchronization validation.
  doctest_discover_tests(${name} PROPERTIES ENVIRONMENT "VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true")
endfunction()

kinex_add_test(test_core test_core.cpp)
kinex_add_test(test_commands test_commands.cpp)
kinex_add_test(test_scene test_scene.cpp)
kinex_add_test(test_scene3d test_scene3d.cpp)  # 3D components, world_transform3
kinex_add_test(test_api_docs test_api_docs.cpp)  # generated kinex.d.ts and docs/api are current

# ---- Runtime (task E4) ---------------------------------------------------------
if(KINEX_WITH_BOX2D)
  # Box2D-specific checks (recorded state hash, physics.* commands on Box2D).
  kinex_add_test(test_physics test_physics.cpp)
  target_link_libraries(test_physics PRIVATE d3physics2d)
  target_compile_definitions(test_physics PRIVATE KINEX_HAS_BOX2D)
endif()
if(KINEX_WITH_D3PHYSICS)
  # D3 Physics-specific checks (recorded state hash, exact clone, speed next to Box2D).
  kinex_add_test(test_physics_d3 test_physics_d3.cpp)
  target_link_libraries(test_physics_d3 PRIVATE d3physics2d)
  # Cell world (CellWorld2D, cells.*) and the D3 Physics extras (physics.explain, joints, ropes, wind).
  kinex_add_test(test_cells test_cells.cpp)
  target_link_libraries(test_cells PRIVATE d3physics2d)
  if(TARGET d3runtime)
    target_link_libraries(test_cells PRIVATE d3runtime)
    target_compile_definitions(test_cells PRIVATE KINEX_TEST_RUNTIME)
  endif()
endif()

# The common contract, run against every backend in this build (docs/physics-backend.md).
kinex_add_test(test_physics_conformance test_physics_conformance.cpp)
target_link_libraries(test_physics_conformance PRIVATE d3physics2d)
if(KINEX_WITH_D3PHYSICS)
  # The 3D sibling (docs/physics3d.md); without D3 Physics there is no 3D backend to test.
  kinex_add_test(test_physics3d_conformance test_physics3d_conformance.cpp)
  target_link_libraries(test_physics3d_conformance PRIVATE d3physics3d)
  kinex_add_test(test_physics3d_d3 test_physics3d_d3.cpp)
  target_link_libraries(test_physics3d_d3 PRIVATE d3physics3d)
endif()
if(TARGET d3sim AND KINEX_WITH_D3PHYSICS)  # the running game without a renderer, on templates/3d-playground
  kinex_add_test(test_sim3d test_sim3d.cpp)
  target_link_libraries(test_sim3d PRIVATE d3sim)
endif()
if(TARGET d3script)
  kinex_add_test(test_script test_script.cpp)
  target_link_libraries(test_script PRIVATE d3script)
  kinex_add_test(test_js test_js.cpp)  # JavaScript VM, ScriptHost, event bus
  target_link_libraries(test_js PRIVATE d3script)
endif()
if(TARGET d3runtime)
  kinex_add_test(test_audio_runtime test_audio_runtime.cpp)
  target_link_libraries(test_audio_runtime PRIVATE d3runtime)
endif()
if(TARGET d3script AND TARGET d3audio)
  kinex_add_test(test_audio test_audio.cpp)
  target_link_libraries(test_audio PRIVATE d3audio d3script)
  # The D3 Physics -> audio bridge compiles against D3 Physics' headers when they are there.
  if(EXISTS ${KINEX_D3PHYSICS_DIR}/d3core/include/d3/core/bridge.h)
    kinex_add_test(test_audio_d3bridge test_audio_d3bridge.cpp)
    target_include_directories(test_audio_d3bridge PRIVATE ${KINEX_D3PHYSICS_DIR}/d3core/include)
    target_link_libraries(test_audio_d3bridge PRIVATE d3audio)
    if(KINEX_WITH_D3PHYSICS)  # the backend's own emission (engine/physics2d/physics_d3.cpp)
      target_link_libraries(test_audio_d3bridge PRIVATE d3physics2d)
      target_compile_definitions(test_audio_d3bridge PRIVATE KINEX_HAS_D3PHYSICS)
    endif()
  endif()
endif()
if(TARGET d3runtime AND TARGET d3platform)
  kinex_add_test(test_runtime test_runtime.cpp)
  target_link_libraries(test_runtime PRIVATE d3runtime d3platform SDL3::SDL3-static)
  kinex_add_test(test_js_runtime test_js_runtime.cpp)  # JS determinism + parity with Luau
  target_link_libraries(test_js_runtime PRIVATE d3runtime)
endif()
kinex_add_test(test_mcp test_mcp.cpp)
target_compile_definitions(test_mcp PRIVATE KINEX_EXE="$<TARGET_FILE:kinex>")
add_dependencies(test_mcp kinex)
if(TARGET d3runtime)
  kinex_add_test(test_mcp_runtime test_mcp_runtime.cpp)
  target_link_libraries(test_mcp_runtime PRIVATE d3runtime)
  target_compile_definitions(test_mcp_runtime PRIVATE KINEX_EXE="$<TARGET_FILE:kinex>")
  add_dependencies(test_mcp_runtime kinex)
endif()
if(TARGET d3runtime)
  kinex_add_test(test_security test_security.cpp)
  target_link_libraries(test_security PRIVATE d3runtime)
endif()
# Q3: seeded fuzz-ish robustness (scene loader, MCP server in-process).
kinex_add_test(test_fuzz test_fuzz.cpp)
# 2D+ light CPU reference (spec 4.15).
kinex_add_test(test_light2p test_light2p.cpp)
target_link_libraries(test_light2p PRIVATE d3light2p)
kinex_add_test(test_layers test_layers.cpp)

# ---- Input (engine/input) -----------------------------------------------------
if(TARGET d3runtime)
  kinex_add_test(test_input test_input.cpp)
  target_link_libraries(test_input PRIVATE d3runtime)
endif()

# ---- Text and UI (engine/text, engine/ui) ---------------------------------------
kinex_add_test(test_text test_text.cpp)
if(TARGET d3runtime)
  kinex_add_test(test_ui test_ui.cpp)
  target_link_libraries(test_ui PRIVATE d3runtime)
endif()

# ---- "Made with Kinex" splash (engine/splash) ----------------------------------
if(TARGET d3runtime)
  kinex_add_test(test_splash test_splash.cpp)
  target_link_libraries(test_splash PRIVATE d3runtime)
endif()
