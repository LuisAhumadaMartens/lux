add_executable(penumbra_web_mse_test
  fake_media_source.cc
  http_byte_stream_provider_test.cc
  mp4_fragment_muxer_test.cc
  mse_player_test.cc
  web_port_test.cc)
target_include_directories(penumbra_web_mse_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(penumbra_web_mse_test PRIVATE
  LUX_TEST_DIR="${PROJECT_SOURCE_DIR}/test")
target_link_libraries(penumbra_web_mse_test PRIVATE
  penumbra::web_mse
  penumbra::web_port
  umbra::demux
  absl::strings
  GTest::gmock
  GTest::gtest_main)
lux_target_options(penumbra_web_mse_test)
gtest_discover_tests(penumbra_web_mse_test
  TEST_PREFIX "penumbra_web_mse_test.")

add_executable(penumbra_web_mse_conformance_test
  fake_media_source.cc
  mse_conformance_test.cc)
target_link_libraries(penumbra_web_mse_conformance_test PRIVATE
  penumbra::conformance_mse penumbra::web_port GTest::gtest_main)
lux_target_options(penumbra_web_mse_conformance_test)
gtest_discover_tests(penumbra_web_mse_conformance_test
  TEST_PREFIX "penumbra_web_mse_conformance." PROPERTIES TIMEOUT 15)

add_executable(penumbra_web_webcodecs_test
  canvas_video_sink_test.cc
  codec_configuration_test.cc
  fake_frame_output.cc
  fake_media_source.cc
  frame_output_test.cc
  output_path_test.cc
  web_audio_sink_test.cc
  web_port_webcodecs_test.cc
  webcodecs_decoder_test.cc)
target_include_directories(penumbra_web_webcodecs_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(penumbra_web_webcodecs_test PRIVATE
  penumbra::conformance_support
  penumbra::reference_player
  penumbra::web_port
  penumbra::web_webcodecs
  umbra::base_test_support
  GTest::gmock
  GTest::gtest_main)
lux_target_options(penumbra_web_webcodecs_test)
gtest_discover_tests(penumbra_web_webcodecs_test
  TEST_PREFIX "penumbra_web_webcodecs_test.")
