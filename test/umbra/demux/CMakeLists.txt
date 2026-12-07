add_executable(umbra_demux_unittests
  byte_queue_test.cc
  caption_extractor_test.cc
  caption_reorder_test.cc
  ebml_test.cc
  fallback_policy_test.cc
  mkv_block_test.cc
  mkv_tracks_test.cc
  mkv_builder.cc
  mkv_demuxer_test.cc
  mkv_golden_test.cc
  mp4_box_test.cc
  mp4_builder.cc
  mp4_demuxer_test.cc
  mp4_fragment_test.cc
  mp4_golden_test.cc
  mp4_source_test.cc
  ts_builder.cc
  ts_demuxer_test.cc
  ts_golden_test.cc
  ts_packet_test.cc
  ts_source_test.cc
  progressive_demuxer_registry_test.cc
  packed_audio_demuxer_test.cc
  ../source/fake_data_source.cc
  test_support.cc)
target_link_libraries(umbra_demux_unittests PRIVATE
  umbra::demux umbra::observability umbra::source umbra::base_test_support
  GTest::gtest_main)
target_compile_definitions(umbra_demux_unittests PRIVATE
  LUX_DEMUX_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
lux_target_options(umbra_demux_unittests)
lux_disable_exceptions(umbra_demux_unittests)
target_compile_options(umbra_demux_unittests PRIVATE
  "$<$<CXX_COMPILER_ID:GNU>:-Wno-array-bounds;-Wno-stringop-overflow;-Wno-free-nonheap-object>")
gtest_discover_tests(umbra_demux_unittests
  TEST_PREFIX "umbra_demux_unittests."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)
