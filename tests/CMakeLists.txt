add_executable(lob_tests test_order_book.cpp test_randomized.cpp test_replay.cpp test_flat_index.cpp test_pool.cpp
                         test_price_ladder.cpp)
target_link_libraries(lob_tests PRIVATE lob lob_replay GTest::gtest_main)
target_compile_definitions(lob_tests PRIVATE LOB_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
include(GoogleTest)
gtest_discover_tests(lob_tests DISCOVERY_TIMEOUT 60)
