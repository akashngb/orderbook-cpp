string(TOUPPER "${CMAKE_BUILD_TYPE}" _bt)
set(_flags "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_bt}}")
string(STRIP "${_flags}" _flags)

add_executable(replay_latency latency.cpp)
target_link_libraries(replay_latency PRIVATE lob_replay)
target_compile_definitions(replay_latency PRIVATE LOB_CXX_FLAGS="${_flags}")

add_executable(lob_micro micro.cpp)
target_link_libraries(lob_micro PRIVATE lob_replay benchmark::benchmark)
