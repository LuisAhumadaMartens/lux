add_executable(desktop_pressure_reader_test ambient_conditions_test.cc)
target_link_libraries(desktop_pressure_reader_test PRIVATE GTest::gtest_main)
if(WIN32)
  target_sources(desktop_pressure_reader_test PRIVATE
    "${PROJECT_SOURCE_DIR}/penumbra/desktop/video/ambient_conditions.cc")
  target_include_directories(desktop_pressure_reader_test PRIVATE
    "${PROJECT_SOURCE_DIR}/penumbra/desktop/internal_include")
  target_link_libraries(desktop_pressure_reader_test PRIVATE penumbra::interface)
else()
  target_link_libraries(desktop_pressure_reader_test PRIVATE penumbra::desktop_port)
endif()
lux_target_options(desktop_pressure_reader_test)
gtest_discover_tests(desktop_pressure_reader_test
  TEST_PREFIX "desktop_pressure_reader_test.")
