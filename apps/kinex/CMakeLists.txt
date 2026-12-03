add_executable(kinex main.cpp)
target_link_libraries(kinex PRIVATE d3engine)
d3_engine_flags(kinex)
