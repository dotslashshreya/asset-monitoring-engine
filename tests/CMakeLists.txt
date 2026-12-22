add_executable(assetd_tests
  assets_test.cpp
  blocking_queue_test.cpp
  engine_test.cpp
  feed_test.cpp
  registry_test.cpp
  ring_buffer_test.cpp
  scheduler_test.cpp
  work_order_test.cpp)

target_link_libraries(assetd_tests PRIVATE assetd_core assetd_warnings GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(assetd_tests
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 60)
