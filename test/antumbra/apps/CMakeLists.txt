add_executable(lux_cli_args_test
  lux_cli_args_test.cc
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli/args.cc")
target_include_directories(lux_cli_args_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli/include"
  "${PROJECT_BINARY_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_args_test PRIVATE
  GTest::gtest_main absl::strings)
lux_target_options(lux_cli_args_test)
gtest_discover_tests(lux_cli_args_test
  TEST_PREFIX "lux_cli_args_test.")

add_executable(lux_cli_playback_loop_test lux_cli_playback_loop_test.cc)
target_include_directories(lux_cli_playback_loop_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_playback_loop_test PRIVATE
  GTest::gtest_main lux::player)
lux_target_options(lux_cli_playback_loop_test)
gtest_discover_tests(lux_cli_playback_loop_test
  TEST_PREFIX "lux_cli_playback_loop_test.")

add_executable(lux_cli_scenario_test lux_cli_scenario_test.cc)
target_link_libraries(lux_cli_scenario_test PRIVATE
  GTest::gtest_main lux_cli_scenario)
lux_target_options(lux_cli_scenario_test)
gtest_discover_tests(lux_cli_scenario_test
  TEST_PREFIX "lux_cli_scenario_test.")

add_executable(lux_cli_scenario_runner_test lux_cli_scenario_runner_test.cc)
target_include_directories(lux_cli_scenario_runner_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_scenario_runner_test PRIVATE
  GTest::gtest_main lux::player lux_cli_scenario)
lux_target_options(lux_cli_scenario_runner_test)
gtest_discover_tests(lux_cli_scenario_runner_test
  TEST_PREFIX "lux_cli_scenario_runner_test.")

add_executable(lux_cli_progress_recorder_test
  lux_cli_progress_recorder_test.cc)
target_include_directories(lux_cli_progress_recorder_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_progress_recorder_test PRIVATE GTest::gtest_main)
lux_target_options(lux_cli_progress_recorder_test)
gtest_discover_tests(lux_cli_progress_recorder_test
  TEST_PREFIX "lux_cli_progress_recorder_test.")

if(LUX_BUILD_UI)
  add_executable(lux_cli_no_ui
    "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli/main.cc"
    "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli/args.cc")
  target_include_directories(lux_cli_no_ui PRIVATE
    "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli/include"
    "${PROJECT_BINARY_DIR}/antumbra/apps/lux-cli")
  target_link_libraries(lux_cli_no_ui PRIVATE lux::player lux_cli_scenario)
  lux_target_options(lux_cli_no_ui)
  set(_no_ui_cli lux_cli_no_ui)
else()
  set(_no_ui_cli lux-cli)
endif()

add_test(NAME lux_cli_no_ui_headless
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
    "$<TARGET_FILE:${_no_ui_cli}>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "file")
add_test(NAME lux_cli_no_ui_windowed
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_no_ui_test.py"
    "$<TARGET_FILE:${_no_ui_cli}>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/progressive_faststart.mp4")
set_tests_properties(lux_cli_no_ui_headless lux_cli_no_ui_windowed PROPERTIES
  LABELS "cli_integration")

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

add_test(NAME lux_cli_headless_display_size
  COMMAND $<TARGET_FILE:lux-cli> --headless --display-size 640x360
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/progressive_faststart.mp4")
set_tests_properties(lux_cli_headless_display_size PROPERTIES
  LABELS "cli_integration")

if(APPLE)
  foreach(_codec IN ITEMS h264 hevc)
    add_test(NAME lux_cli_headless_videotoolbox_${_codec}
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/cli_hardware_decode_test.py"
        "$<TARGET_FILE:lux-cli>"
        "${PROJECT_SOURCE_DIR}/test/fixtures/decode" "${_codec}")
    set_tests_properties(lux_cli_headless_videotoolbox_${_codec} PROPERTIES
      LABELS "cli_integration"
      SKIP_RETURN_CODE 77
      TIMEOUT 90)
  endforeach()
endif()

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

add_test(NAME lux_cli_headless_hls_gap
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "hls-gap")
set_tests_properties(lux_cli_headless_hls_gap PROPERTIES
  LABELS "cli_integration")

foreach(_variant IN ITEMS master master-invalid)
  add_test(NAME lux_cli_headless_hls_${_variant}
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
      "$<TARGET_FILE:lux-cli>"
      "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "hls-${_variant}")
  set_tests_properties(lux_cli_headless_hls_${_variant} PROPERTIES
    LABELS "cli_integration")
endforeach()

foreach(_container IN ITEMS ts fmp4)
  add_test(NAME lux_cli_headless_hls_paced_${_container}
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
      "$<TARGET_FILE:lux-cli>"
      "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures"
      "hls-paced-${_container}")
  set_tests_properties(lux_cli_headless_hls_paced_${_container} PROPERTIES
    LABELS "cli_integration")
endforeach()

foreach(_clip IN ITEMS av video-only audio-only)
  add_test(NAME lux_cli_headless_clip_paced_${_clip}
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
      "$<TARGET_FILE:lux-cli>"
      "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures"
      "clip-paced-${_clip}")
  set_tests_properties(lux_cli_headless_clip_paced_${_clip} PROPERTIES
    LABELS "cli_integration")
endforeach()

add_test(NAME lux_cli_headless_clip_drops
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "clip-drops")
set_tests_properties(lux_cli_headless_clip_drops PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_cli_headless_dash_split_paced
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "dash-split-paced")
set_tests_properties(lux_cli_headless_dash_split_paced PROPERTIES
  LABELS "cli_integration")

foreach(_format IN ITEMS hls dash)
  add_test(NAME lux_cli_headless_${_format}_plain
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
      "$<TARGET_FILE:lux-cli>"
      "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "${_format}-plain")
  set_tests_properties(lux_cli_headless_${_format}_plain PROPERTIES
    LABELS "cli_integration")
  if(LUX_BUILD_UI AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
    add_test(NAME lux_cli_windowed_${_format}_plain
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
        "$<TARGET_FILE:lux-cli>"
        "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "${_format}-plain-windowed")
    set_tests_properties(lux_cli_windowed_${_format}_plain PROPERTIES
      LABELS "cli_integration"
      RESOURCE_LOCK lux_display_link_window
      SKIP_RETURN_CODE 77
      TIMEOUT 75)
  endif()
endforeach()

add_test(NAME lux_cli_headless_plain_dash_segment_base
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "plain-dash")
set_tests_properties(lux_cli_headless_plain_dash_segment_base PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_cli_headless_https
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "https")
set_tests_properties(lux_cli_headless_https PROPERTIES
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

add_test(NAME lux_cli_headless_scenario
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_scenario_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/progressive_faststart.mp4"
    "${PROJECT_SOURCE_DIR}/tools/evidence/make_seek_scenario.py")
set_tests_properties(lux_cli_headless_scenario PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_cli_unsupported_scheme_exit
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_exit_test.py"
    "$<TARGET_FILE:lux-cli>" "custom-scheme://media" "14")
set_tests_properties(lux_cli_unsupported_scheme_exit PROPERTIES
  LABELS "cli_integration")

add_test(NAME cli_http_integration_unittests
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_cli_http_integration.py")
set_tests_properties(cli_http_integration_unittests PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_cli_headless_evidence
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_evidence_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/progressive_faststart.mp4"
    "${PROJECT_SOURCE_DIR}/tools/evidence/check.py")
set_tests_properties(lux_cli_headless_evidence PROPERTIES
  LABELS "cli_integration")
