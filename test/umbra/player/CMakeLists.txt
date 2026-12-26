add_library(umbra_player_fixture_source STATIC fixture_source.cc)
add_library(lux_test::fixture_source ALIAS umbra_player_fixture_source)
target_include_directories(umbra_player_fixture_source PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra_player_fixture_source PUBLIC
  umbra::player umbra::pipeline penumbra::interface)
lux_target_options(umbra_player_fixture_source)
lux_disable_exceptions(umbra_player_fixture_source)

add_library(umbra_player_test_support STATIC player_fixture.cc)
add_library(lux_test::player_fixture ALIAS umbra_player_test_support)
target_include_directories(umbra_player_test_support PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(umbra_player_test_support PUBLIC
  lux_test::fixture_source
  umbra::player umbra::pipeline lux_test::fake_sample_source
  lux_test::fake_port umbra::base_test_support umbra::observability
  umbra::settings GTest::gtest)
if(LUX_PORT STREQUAL "desktop")
  target_link_libraries(umbra_player_test_support PUBLIC penumbra::desktop_port)
elseif(LUX_PORT STREQUAL "apple")
  target_link_libraries(umbra_player_test_support PUBLIC penumbra::apple_port)
endif()
lux_target_options(umbra_player_test_support)
lux_disable_exceptions(umbra_player_test_support)

add_library(umbra_caption_conformance_fixture STATIC
  caption_conformance_fixture.cc
  "${PROJECT_SOURCE_DIR}/test/umbra/demux/mkv_builder.cc"
  "${PROJECT_SOURCE_DIR}/test/umbra/demux/mp4_builder.cc"
  "${PROJECT_SOURCE_DIR}/test/umbra/demux/ts_builder.cc"
  "${PROJECT_SOURCE_DIR}/test/umbra/source/fake_http_transport.cc"
  "${PROJECT_SOURCE_DIR}/test/umbra/source/fake_stream_provider.cc")
target_include_directories(umbra_caption_conformance_fixture
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
  PRIVATE
    "${PROJECT_SOURCE_DIR}/test/umbra/demux"
    "${PROJECT_SOURCE_DIR}/test/umbra/source")
target_link_libraries(umbra_caption_conformance_fixture PUBLIC
  umbra::player umbra::pipeline umbra::base_test_support GTest::gtest)
lux_target_options(umbra_caption_conformance_fixture)
lux_disable_exceptions(umbra_caption_conformance_fixture)

add_executable(umbra_player_unittests
  ad_restriction_player_test.cc
  ad_seek_player_test.cc
  server_guided_player_test.cc
  client_side_player_test.cc
  timed_metadata_player_test.cc
  video_output_player_test.cc
  adaptation_limits_player_test.cc
  can_play_type_test.cc
  hls_text_refresher_test.cc
  delivery_statistics_player_test.cc
  drm_events_player_test.cc
  ass_parser_test.cc
  events_test.cc
  language_preferences_test.cc
  video_fill_test.cc
  output_limits_statistics_player_test.cc
  player_evidence_test.cc
  player_caption_preferences_test.cc
  player_text_settings_test.cc
  player_log_output_test.cc
  player_test.cc
  player_url_test.cc
  single_byte_encoding_test.cc
  srt_parser_test.cc
  caption_conformance_test.cc
  dash_text_loader_test.cc
  source_router_capabilities_test.cc
  source_router_elementary_test.cc
  source_router_fallback_test.cc
  source_router_local_file_test.cc
  source_router_open_retry_test.cc
  source_router_test.cc
  text_track_test.cc
  text_track_routing_test.cc
  url_text_tracks_test.cc
  webvtt_cue_style_test.cc
  webvtt_test.cc
  webvtt_wpt_test.cc
  value_types_test.cc)
target_link_libraries(umbra_player_unittests PRIVATE
  lux_test::player_fixture umbra_caption_conformance_fixture
  penumbra::subtitle_charset GTest::gtest_main)
target_include_directories(umbra_player_unittests PRIVATE
  "${PROJECT_SOURCE_DIR}/test/umbra/pipeline"
  "${PROJECT_SOURCE_DIR}/test/umbra/source"
  "${PROJECT_SOURCE_DIR}/test/umbra/demux"
  "${PROJECT_SOURCE_DIR}/umbra/text/internal_include")
target_compile_definitions(umbra_player_unittests PRIVATE
  LUX_ROUTER_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/test/umbra/manifest/fixtures"
  LUX_ADAPTIVE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures"
  LUX_PROGRESSIVE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures"
  LUX_FALLBACK_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/test/fixtures/fallback_demux"
  LUX_MEDIA_ERROR_CODES="${PROJECT_SOURCE_DIR}/test/fixtures/media_error_codes.txt")
if(LUX_PORT STREQUAL "desktop")
  target_compile_definitions(umbra_player_unittests PRIVATE
    LUX_PLAYER_DESKTOP_E2E=1
    LUX_DECODE_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/test/fixtures/decode")
elseif(LUX_PORT STREQUAL "apple")
  target_compile_definitions(umbra_player_unittests PRIVATE
    LUX_PLAYER_APPLE_PORT=1)
endif()
lux_target_options(umbra_player_unittests)
lux_disable_exceptions(umbra_player_unittests)
gtest_discover_tests(umbra_player_unittests
  TEST_PREFIX "umbra_player_unittests."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)
