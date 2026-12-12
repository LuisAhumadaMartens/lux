add_executable(umbra_text_unittests caption_layout_test.cc cea_decoder_test.cc imsc_isd_test.cc layout_test.cc style_test.cc ttml_parser_test.cc)
target_link_libraries(umbra_text_unittests PRIVATE
  umbra::text GTest::gtest_main)
target_compile_definitions(umbra_text_unittests PRIVATE
  LUX_IMSC_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/imsc")
lux_target_options(umbra_text_unittests)
gtest_discover_tests(umbra_text_unittests
  TEST_PREFIX "umbra_text_unittests.")
