add_library(lob_replay INTERFACE)
target_include_directories(lob_replay INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(lob_replay INTERFACE lob)

add_executable(itch_extract itch_extract.cpp)
target_link_libraries(itch_extract PRIVATE lob_replay)

add_executable(replay_check replay_check.cpp)
target_link_libraries(replay_check PRIVATE lob_replay)
