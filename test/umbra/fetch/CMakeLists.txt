add_executable(umbra_fetch_unittests
  content_steering_test.cc
  init_cache_test.cc
  recovery_ladder_test.cc
  recovery_primitives_test.cc
  segment_fetcher_test.cc)
target_link_libraries(umbra_fetch_unittests PRIVATE
  umbra::fetch lux_test::fake_port umbra::base_test_support
  GTest::gtest_main)
target_include_directories(umbra_fetch_unittests PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}")
lux_target_options(umbra_fetch_unittests)
target_compile_options(umbra_fetch_unittests PRIVATE -fno-exceptions)
gtest_discover_tests(umbra_fetch_unittests
  TEST_PREFIX "umbra_fetch_unittests."
  DISCOVERY_TIMEOUT 60)
