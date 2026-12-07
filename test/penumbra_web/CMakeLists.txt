add_executable(penumbra_web_mse_test
  fake_media_source.cc
  mp4_fragment_muxer_test.cc
  mse_player_test.cc)
target_include_directories(penumbra_web_mse_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(penumbra_web_mse_test PRIVATE
  penumbra::web_mse
  umbra::demux
  absl::strings
  GTest::gmock
  GTest::gtest_main)
lux_target_options(penumbra_web_mse_test)
gtest_discover_tests(penumbra_web_mse_test
  TEST_PREFIX "penumbra_web_mse_test.")
