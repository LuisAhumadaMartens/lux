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

add_executable(lux_font_subsetter_test font_subsetter_test.cc)
target_include_directories(lux_font_subsetter_test PRIVATE
  "${PROJECT_SOURCE_DIR}/test/umbra/theme")
target_link_libraries(lux_font_subsetter_test PRIVATE
  GTest::gtest_main lux_theme_tool umbra::theme harfbuzz::harfbuzz-subset)
lux_target_options(lux_font_subsetter_test)
lux_disable_exceptions(lux_font_subsetter_test)
gtest_discover_tests(lux_font_subsetter_test
  TEST_PREFIX "lux_font_subsetter_test.")

add_executable(lux_theme_tool_test lux_theme_tool_test.cc)
target_include_directories(lux_theme_tool_test PRIVATE
  "${PROJECT_SOURCE_DIR}/test/umbra/theme")
target_compile_definitions(lux_theme_tool_test PRIVATE
  LUX_THEME_CORPUS="${PROJECT_SOURCE_DIR}/design/contract/corpus"
  LUX_THEME_FIXTURES="${PROJECT_SOURCE_DIR}/tools/design/fixtures")
target_link_libraries(lux_theme_tool_test PRIVATE
  GTest::gtest_main lux_theme_tool umbra::theme penumbra::desktop_crypto
  harfbuzz::harfbuzz-subset absl::strings)
lux_target_options(lux_theme_tool_test)
lux_disable_exceptions(lux_theme_tool_test)
gtest_discover_tests(lux_theme_tool_test
  TEST_PREFIX "lux_theme_tool_test.")
target_sources(lux_theme_tool_test PRIVATE lux_theme_guide_test.cc)
target_compile_definitions(lux_theme_tool_test PRIVATE
  LUX_CLASSIC_THEME="${PROJECT_SOURCE_DIR}/themes/classic"
  LUX_THEME_GUIDE_EXAMPLES="${PROJECT_SOURCE_DIR}/test/fixtures/theme_animation")

add_executable(lux_cli_playback_loop_test lux_cli_playback_loop_test.cc)
target_include_directories(lux_cli_playback_loop_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_playback_loop_test PRIVATE
  GTest::gtest_main lux::player)
lux_target_options(lux_cli_playback_loop_test)
gtest_discover_tests(lux_cli_playback_loop_test
  TEST_PREFIX "lux_cli_playback_loop_test.")

add_executable(lux_cli_interrupt_test lux_cli_interrupt_test.cc)
target_include_directories(lux_cli_interrupt_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_interrupt_test PRIVATE GTest::gtest_main)
lux_target_options(lux_cli_interrupt_test)
gtest_discover_tests(lux_cli_interrupt_test
  TEST_PREFIX "lux_cli_interrupt_test.")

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

add_executable(lux_cli_live_evidence_test lux_cli_live_evidence_test.cc)
target_include_directories(lux_cli_live_evidence_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_live_evidence_test PRIVATE
  GTest::gtest_main lux::player)
lux_target_options(lux_cli_live_evidence_test)
gtest_discover_tests(lux_cli_live_evidence_test
  TEST_PREFIX "lux_cli_live_evidence_test.")

add_executable(lux_cli_progress_recorder_test
  lux_cli_progress_recorder_test.cc)
target_include_directories(lux_cli_progress_recorder_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_progress_recorder_test PRIVATE GTest::gtest_main)
lux_target_options(lux_cli_progress_recorder_test)
gtest_discover_tests(lux_cli_progress_recorder_test
  TEST_PREFIX "lux_cli_progress_recorder_test.")

add_executable(lux_cli_seek_latency_recorder_test
  lux_cli_seek_latency_recorder_test.cc)
target_include_directories(lux_cli_seek_latency_recorder_test PRIVATE
  "${PROJECT_SOURCE_DIR}/antumbra/apps/lux-cli")
target_link_libraries(lux_cli_seek_latency_recorder_test PRIVATE
  GTest::gtest_main)
lux_target_options(lux_cli_seek_latency_recorder_test)
gtest_discover_tests(lux_cli_seek_latency_recorder_test
  TEST_PREFIX "lux_cli_seek_latency_recorder_test.")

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

add_test(NAME lux_theme_binary_usage COMMAND lux-theme --help)
add_test(NAME lux_theme_binary_rejects_missing_input
  COMMAND lux-theme check "${CMAKE_CURRENT_BINARY_DIR}/no-such-theme")
set_tests_properties(lux_theme_binary_usage PROPERTIES
  PASS_REGULAR_EXPRESSION "usage: lux-theme check")
set_tests_properties(lux_theme_binary_rejects_missing_input PROPERTIES
  PASS_REGULAR_EXPRESSION "theme.input.missing")
set_tests_properties(lux_theme_binary_usage
  lux_theme_binary_rejects_missing_input PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_theme_official_themes
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/design/check_themes.py"
    --tool "$<TARGET_FILE:lux-theme>")
set_tests_properties(lux_theme_official_themes PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_theme_design_guide
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/theme_design_guide_test.py"
    "$<TARGET_FILE:lux-theme>")
set_tests_properties(lux_theme_design_guide PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_theme_guide_examples
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/design/check_guide_themes.py"
    --tool "$<TARGET_FILE:lux-theme>")
set_tests_properties(lux_theme_guide_examples PROPERTIES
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

foreach(_fixture IN ITEMS opus.ogg vorbis.ogg vp8.avi)
  add_test(NAME lux_cli_headless_fallback_${_fixture}
    COMMAND $<TARGET_FILE:lux-cli> --headless
      "${PROJECT_SOURCE_DIR}/test/fixtures/fallback_demux/${_fixture}")
  set_tests_properties(lux_cli_headless_fallback_${_fixture} PROPERTIES
    LABELS "cli_integration")
endforeach()

add_test(NAME lux_cli_headless_display_size
  COMMAND $<TARGET_FILE:lux-cli> --headless --display-size 640x360
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/progressive_faststart.mp4")
set_tests_properties(lux_cli_headless_display_size PROPERTIES
  LABELS "cli_integration")

if(APPLE AND LUX_FFMPEG_PATENT_DECODERS)
  foreach(_fixture IN ITEMS h264 hevc hevc_main10 av1 av1_main10)
    add_test(NAME lux_cli_headless_videotoolbox_${_fixture}
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/cli_hardware_decode_test.py"
        "$<TARGET_FILE:lux-cli>"
        "${PROJECT_SOURCE_DIR}/test/fixtures/decode" "${_fixture}")
    set_tests_properties(lux_cli_headless_videotoolbox_${_fixture} PROPERTIES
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

foreach(_container IN ITEMS ts ts-late fmp4)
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

foreach(_format IN ITEMS hls dash)
  add_test(NAME lux_cli_headless_${_format}_file
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_integration_test.py"
      "$<TARGET_FILE:lux-cli>"
      "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "${_format}-file")
  set_tests_properties(lux_cli_headless_${_format}_file PROPERTIES
    LABELS "cli_integration")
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

if(NOT WIN32)
  add_test(NAME lux_cli_headless_interrupt
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/cli_interrupt_test.py"
      "$<TARGET_FILE:lux-cli>"
      "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/progressive_faststart.mp4")
  set_tests_properties(lux_cli_headless_interrupt PROPERTIES
    LABELS "cli_integration")
endif()

add_test(NAME lux_cli_unsupported_scheme_exit
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_exit_test.py"
    "$<TARGET_FILE:lux-cli>" "custom-scheme://media" "14")
set_tests_properties(lux_cli_unsupported_scheme_exit PROPERTIES
  LABELS "cli_integration")

set(_http_fault_scenarios
  hls-playlist-404
  hls-playlist-410
  hls-playlist-502
  hls-playlist-hang-up
  hls-playlist-stalled
  hls-segment-404
  hls-segment-410
  hls-segment-429-long-retry-after
  hls-segment-429-retry-after
  hls-segment-500
  hls-segment-503
  hls-segment-hang-up
  hls-segment-permanent-503
  hls-segment-permanent-reset
  hls-segment-reset-peer
  hls-segment-short-content-length
  hls-segment-stalled
  hls-segment-stalled-midway
  hls-segment-truncated-body
  hls-sliced-bodies
  progressive-404
  progressive-410
  progressive-503
  progressive-permanent-503
  progressive-permanent-short-content-length
  progressive-reset-peer
  progressive-short-content-length
  progressive-stalled
  progressive-stalled-midway
  progressive-truncated-body
  refused-connection
  unresolvable-host
)
foreach(_scenario IN LISTS _http_fault_scenarios)
  add_test(NAME "lux_cli_http_fault_${_scenario}"
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/cli_http_fault_test.py"
      "$<TARGET_FILE:lux-cli>"
      "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "${_scenario}")
  set_tests_properties("lux_cli_http_fault_${_scenario}" PROPERTIES
    LABELS "cli_integration;network_fault"
    TIMEOUT 150)
endforeach()

foreach(_scenario IN ITEMS
    join
    join-parts
    blocking-reload
    polling
    delta-updates
    no-delta-updates
    missing-history
    bad-request
    unavailable
    parts
    failing-hints
    rendition-switch
    bandwidth-step
    no-preload-hints)
  add_test(NAME "lux_cli_ll_hls_${_scenario}"
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/cli_ll_hls_test.py"
      "$<TARGET_FILE:lux-cli>"
      "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures" "${_scenario}")
  set_tests_properties("lux_cli_ll_hls_${_scenario}" PROPERTIES
    LABELS "cli_integration"
    TIMEOUT 150)
endforeach()

add_test(NAME cli_http_fault_unittests
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_cli_http_fault.py")
set_tests_properties(cli_http_fault_unittests PROPERTIES
  LABELS "cli_integration")

add_test(NAME cli_http_integration_unittests
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_cli_http_integration.py")
set_tests_properties(cli_http_integration_unittests PROPERTIES
  LABELS "cli_integration")

add_test(NAME lux_cli_udp_playback
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_udp_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/h264_aac.ts")
set_tests_properties(lux_cli_udp_playback PROPERTIES
  LABELS "cli_integration"
  TIMEOUT 240)

add_test(NAME lux_cli_udp_ffmpeg_multicast
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_udp_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/h264_aac.ts"
    --ffmpeg-multicast)
set_tests_properties(lux_cli_udp_ffmpeg_multicast PROPERTIES
  LABELS "cli_integration"
  SKIP_RETURN_CODE 77
  TIMEOUT 120)

add_test(NAME lux_cli_headless_evidence
  COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/cli_evidence_test.py"
    "$<TARGET_FILE:lux-cli>"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures/progressive_faststart.mp4"
    "${PROJECT_SOURCE_DIR}/tools/evidence/check.py")
set_tests_properties(lux_cli_headless_evidence PROPERTIES
  LABELS "cli_integration")
