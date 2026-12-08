add_library(frame_stamp_tool_core STATIC frame_stamp_tool.cc)
target_include_directories(frame_stamp_tool_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(frame_stamp_tool_core PUBLIC penumbra::reference_player)
lux_target_options(frame_stamp_tool_core)
add_executable(frame_stamp_tool frame_stamp_tool_main.cc)
target_link_libraries(frame_stamp_tool PRIVATE frame_stamp_tool_core)
lux_target_options(frame_stamp_tool)

add_executable(penumbra_reference_player_test
  audio_continuity_test.cc
  audio_ring_test.cc
  decoder_chain_test.cc
  decoder_selection_test.cc
  drop_attribution_test.cc
  frame_stamp_test.cc
  frame_stamp_tool_test.cc
  media_clock_test.cc
  player_test.cc
  presentation_controller_test.cc
  video_cadence_test.cc
  video_frame_selector_test.cc
  scripted_decoder.cc)
target_include_directories(penumbra_reference_player_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/test")
target_link_libraries(penumbra_reference_player_test PRIVATE
  penumbra::reference_player
  frame_stamp_tool_core
  penumbra_fake_port
  umbra::base_test_support
  GTest::gtest_main)
target_compile_definitions(penumbra_reference_player_test PRIVATE
  "LUX_STAMPED_FIXTURE_DIR=\"${PROJECT_SOURCE_DIR}/test/fixtures/web/stamped\"")
lux_target_options(penumbra_reference_player_test)
gtest_discover_tests(penumbra_reference_player_test
  TEST_PREFIX "penumbra_reference_player_test.")
