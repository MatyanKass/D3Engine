add_executable(kinex_light2p main.cpp)
target_link_libraries(kinex_light2p PRIVATE d3light2p)
d3_engine_flags(kinex_light2p)
