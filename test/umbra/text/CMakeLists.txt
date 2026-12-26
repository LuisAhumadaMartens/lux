add_executable(umbra_text_unittests caption_avoidance_test.cc caption_layout_test.cc cea_decoder_test.cc imsc_isd_test.cc layout_test.cc png_decoder_test.cc style_test.cc ttml_image_test.cc ttml_parser_test.cc ttml_sample_test.cc vertical_orientation_test.cc webvtt_spec_layout_test.cc)
target_link_libraries(umbra_text_unittests PRIVATE
  umbra::text GTest::gtest_main)
target_compile_definitions(umbra_text_unittests PRIVATE
  LUX_IMSC_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/imsc"
  LUX_PNG_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/png")
lux_target_options(umbra_text_unittests)
gtest_discover_tests(umbra_text_unittests
  TEST_PREFIX "umbra_text_unittests.")

add_executable(text_parser_benchmark text_parser_benchmark.cc)
target_link_libraries(text_parser_benchmark PRIVATE
  umbra::text benchmark::benchmark_main)
lux_target_options(text_parser_benchmark)
add_test(NAME text_parser_benchmark
  COMMAND text_parser_benchmark --benchmark_min_time=0.01s)
set_tests_properties(text_parser_benchmark PROPERTIES LABELS benchmark)
