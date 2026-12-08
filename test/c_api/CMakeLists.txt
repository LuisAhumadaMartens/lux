add_executable(lux_c_api_consumer c_api_consumer.c c_api_test.cc)
set_target_properties(lux_c_api_consumer PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  C_EXTENSIONS OFF)
lux_target_options(lux_c_api_consumer)
lux_disable_exceptions(lux_c_api_consumer)
target_link_libraries(lux_c_api_consumer PRIVATE
  umbra::c_api umbra::manifest umbra::observability lux_test::fake_port
  lux_test::fake_sample_source GTest::gtest_main)
if(LUX_PORT STREQUAL "desktop")
  target_sources(lux_c_api_consumer PRIVATE c_api_playback_consumer.c)
  target_link_libraries(lux_c_api_consumer PRIVATE
    lux::player umbra::base_test_support umbra::source)
  target_include_directories(lux_c_api_consumer PRIVATE
    "${PROJECT_SOURCE_DIR}/penumbra/desktop/internal_include")
  target_compile_definitions(lux_c_api_consumer PRIVATE
    LUX_C_API_DESKTOP_PLAYBACK=1
    LUX_PROGRESSIVE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures")
endif()
target_include_directories(lux_c_api_consumer PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/c_api/internal_include"
  "${PROJECT_SOURCE_DIR}/umbra/player/include"
  "${PROJECT_SOURCE_DIR}/umbra/player/internal_include"
  "${PROJECT_SOURCE_DIR}/umbra/pipeline/internal_include"
  "${PROJECT_SOURCE_DIR}/test/penumbra_interface"
  "${PROJECT_SOURCE_DIR}/test/umbra/pipeline")
lux_target_options(lux_c_api_consumer)
gtest_discover_tests(lux_c_api_consumer
  TEST_PREFIX "lux_c_api_consumer."
  PROPERTIES LABELS integration DISCOVERY_TIMEOUT 60)
if(TARGET umbra::player_ui)
  target_sources(lux_c_api_consumer PRIVATE
    c_api_caption_test.cc c_api_ui_consumer.c c_api_ui_test.cc)
  target_link_libraries(lux_c_api_consumer PRIVATE umbra::ui)
endif()

add_executable(lux_c_api_ui_unsupported_test
  c_api_ui_unsupported_test.cc
  "${PROJECT_SOURCE_DIR}/umbra/c_api/ui_c_api_unsupported.cc")
target_include_directories(lux_c_api_ui_unsupported_test PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/c_api/include"
  "${PROJECT_SOURCE_DIR}/umbra/c_api/internal_include")
target_link_libraries(lux_c_api_ui_unsupported_test PRIVATE
  umbra::player GTest::gtest_main)
lux_target_options(lux_c_api_ui_unsupported_test)
lux_disable_exceptions(lux_c_api_ui_unsupported_test)
gtest_discover_tests(lux_c_api_ui_unsupported_test
  TEST_PREFIX "lux_c_api_ui_unsupported_test."
  DISCOVERY_TIMEOUT 60)
