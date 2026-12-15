add_executable(lob_tests test_order_book.cpp test_randomized.cpp)
target_link_libraries(lob_tests PRIVATE lob GTest::gtest_main)
include(GoogleTest)
gtest_discover_tests(lob_tests DISCOVERY_TIMEOUT 60)
