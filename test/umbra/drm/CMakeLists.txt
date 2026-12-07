add_executable(umbra_drm_unittests drm_test.cc)
target_link_libraries(umbra_drm_unittests PRIVATE
  umbra::drm GTest::gtest_main Threads::Threads)
lux_target_options(umbra_drm_unittests)
lux_disable_exceptions(umbra_drm_unittests)
gtest_discover_tests(umbra_drm_unittests
  TEST_PREFIX "umbra_drm_unittests."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 60)
