add_library(d3engine STATIC
  core/log.cpp
  core/detmath.cpp
  core/rng.cpp
  core/clock.cpp
  core/hash.cpp
  commands/schema.cpp
  commands/registry.cpp
  commands/journal.cpp
  commands/builtin.cpp
  commands/builtin_journal.cpp
  commands/builtin_scene.cpp
  commands/builtin_project.cpp
  core/paths.cpp
  scene/components.cpp
  scene/entity.cpp
  scene/scene.cpp
  scene/serialize_json.cpp
  scene/project.cpp
  scene/describe.cpp
)
target_include_directories(d3engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(d3engine PUBLIC nlohmann_json::nlohmann_json)
d3_engine_flags(d3engine)
