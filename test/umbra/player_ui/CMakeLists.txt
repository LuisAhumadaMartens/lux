add_executable(umbra_player_ui_unittests
  player_ui_adapter_test.cc)
target_link_libraries(umbra_player_ui_unittests PRIVATE
  umbra::player_ui umbra::ui lux_test::player_fixture GTest::gtest_main)
lux_target_options(umbra_player_ui_unittests)
lux_disable_exceptions(umbra_player_ui_unittests)
gtest_discover_tests(umbra_player_ui_unittests
  TEST_PREFIX "umbra_player_ui_unittests."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)
