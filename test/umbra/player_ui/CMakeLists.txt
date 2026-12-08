add_executable(umbra_player_ui_unittests
  caption_frame_test.cc
  player_ui_adapter_test.cc)
target_link_libraries(umbra_player_ui_unittests PRIVATE
  umbra::player_ui umbra::ui umbra::text lux_test::player_fixture
  GTest::gtest_main)
target_include_directories(umbra_player_ui_unittests PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/player/internal_include")
target_compile_definitions(umbra_player_ui_unittests PRIVATE
  LUX_CAPTION_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/caption_golden")
lux_target_options(umbra_player_ui_unittests)
lux_disable_exceptions(umbra_player_ui_unittests)
gtest_discover_tests(umbra_player_ui_unittests
  TEST_PREFIX "umbra_player_ui_unittests."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)
