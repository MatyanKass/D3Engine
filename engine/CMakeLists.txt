add_library(d3engine STATIC
  core/log.cpp
  core/detmath.cpp
  core/rng.cpp
  core/clock.cpp
  core/hash.cpp
)
target_include_directories(d3engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(d3engine PUBLIC nlohmann_json::nlohmann_json)
d3_engine_flags(d3engine)
