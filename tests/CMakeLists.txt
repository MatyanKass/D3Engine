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
  doctest_discover_tests(${name})
endfunction()

kinex_add_test(test_core test_core.cpp)
kinex_add_test(test_commands test_commands.cpp)
kinex_add_test(test_scene test_scene.cpp)
