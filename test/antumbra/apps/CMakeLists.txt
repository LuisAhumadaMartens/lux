add_executable(lux_cli_args_test
  lux_cli_args_test.cc
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli/args.cc")
target_include_directories(lux_cli_args_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli/include"
  "${PROJECT_BINARY_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_args_test PRIVATE
  absl::strings
  GTest::gtest_main)
lux_target_options(lux_cli_args_test)
gtest_discover_tests(lux_cli_args_test
  TEST_PREFIX "lux_cli_args_test.")

add_test(NAME lux_cli_settings_metadata
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_settings_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/docs/reference/settings/index.json")
set_tests_properties(lux_cli_settings_metadata PROPERTIES
  LABELS "cli_integration")

foreach(_case IN ITEMS mp4 ts webm mkv)
  if(_case STREQUAL "mp4")
    set(_media "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/progressive_faststart.mp4")
  elseif(_case STREQUAL "ts")
    set(_media "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/h264_aac.ts")
  elseif(_case STREQUAL "webm")
    set(_media "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/webm_vp8_vorbis.webm")
  else()
    set(_media "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/cli_h264_aac.mkv")
  endif()
  add_test(NAME lux_cli_headless_${_case}
    COMMAND $<TARGET_FILE:lux-cli> --headless "${_media}")
  set_tests_properties(lux_cli_headless_${_case} PROPERTIES
    LABELS "cli_integration")
endforeach()

add_test(NAME lux_cli_headless_start
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_start_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures")
set_tests_properties(lux_cli_headless_start PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_cli_headless_http
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures")
set_tests_properties(lux_cli_headless_http PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_cli_headless_file_url
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "file")
set_tests_properties(lux_cli_headless_file_url PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_cli_observability
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_observability_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/progressive_faststart.mp4")
set_tests_properties(lux_cli_observability PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_cli_unsupported_scheme_exit
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_exit_test.py"
    "$<TARGET_FILE:lux-cli>" "custom-scheme://media" "14")
set_tests_properties(lux_cli_unsupported_scheme_exit PROPERTIES
  LABELS "cli_integration")
