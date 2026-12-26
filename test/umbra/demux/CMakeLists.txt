add_executable(umbra_demux_unittests
  byte_queue_test.cc
  caption_extractor_test.cc
  caption_reorder_test.cc
  decode_time_deriver_test.cc
  ebml_test.cc
  fallback_policy_test.cc
  flv_builder.cc
  flv_demuxer_test.cc
  flv_parsers_test.cc
  mkv_block_test.cc
  mkv_tracks_test.cc
  mkv_builder.cc
  mkv_demuxer_test.cc
  mkv_golden_test.cc
  mp4_box_test.cc
  mp4_colour_golden_test.cc
  mp4_builder.cc
  mp4_demuxer_test.cc
  mp4_fragment_test.cc
  mp4_golden_test.cc
  mp4_hybrid_test.cc
  mp4_lossless_audio_test.cc
  mp4_protection_golden_test.cc
  mp4_protection_test.cc
  mp4_source_test.cc
  ts_builder.cc
  ts_demuxer_test.cc
  ts_golden_test.cc
  ts_packet_test.cc
  ts_rtp_jitter_test.cc
  ts_source_test.cc
  progressive_demuxer_registry_test.cc
  packed_audio_demuxer_test.cc
  ../source/fake_data_source.cc
  test_support.cc)
target_link_libraries(umbra_demux_unittests PRIVATE
  umbra::demux umbra::drm_license umbra::observability umbra::source
  umbra::base_test_support penumbra::protocol GTest::gtest_main)
target_include_directories(umbra_demux_unittests PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../observability")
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

add_executable(demux_benchmark
  demux_benchmark.cc
  mp4_builder.cc
  ts_builder.cc
  test_support.cc)
target_link_libraries(demux_benchmark PRIVATE
  umbra::demux penumbra::protocol benchmark::benchmark_main)
lux_target_options(demux_benchmark)
lux_disable_exceptions(demux_benchmark)
add_test(NAME demux_benchmark
  COMMAND demux_benchmark --benchmark_min_time=0.01s)
set_tests_properties(demux_benchmark PROPERTIES LABELS benchmark)
