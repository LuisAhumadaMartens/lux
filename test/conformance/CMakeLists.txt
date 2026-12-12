set(_conformance_tools "${PROJECT_SOURCE_DIR}/tools/conformance")
set(_assets "${_conformance_tools}/assets.py")
set(_assets_data "${CMAKE_CURRENT_BINARY_DIR}/conformance_assets.cmake")

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/manifest.yaml"
  "${_assets}"
  "${_conformance_tools}/manifest.py"
  "${_conformance_tools}/verify_stamps.py"
  "${_conformance_tools}/yaml_subset.py"
  "${PROJECT_SOURCE_DIR}/settings/meta-schema.toml"
  "${PROJECT_SOURCE_DIR}/errors/catalogue.toml")
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${_assets}" cmake --output "${_assets_data}"
  RESULT_VARIABLE _assets_result
  ERROR_VARIABLE _assets_error)
if(NOT _assets_result EQUAL 0)
  message(FATAL_ERROR "The conformance manifest is invalid:\n${_assets_error}")
endif()
include("${_assets_data}")

set(_long_rate_clip stamped-h264-aac-10min-mp4)
foreach(_id IN LISTS LUX_CONFORMANCE_ASSET_IDS)
  set(_test "conformance.asset.${_id}")
  if(LUX_CONFORMANCE_ASSET_KIND_${_id} STREQUAL "remote")
    add_test(NAME "${_test}"
      COMMAND "${Python3_EXECUTABLE}" "${_assets}" probe --ids "${_id}")
    set_tests_properties("${_test}" PROPERTIES SKIP_RETURN_CODE 77)
  else()
    add_test(NAME "${_test}"
      COMMAND "${Python3_EXECUTABLE}" "${_assets}" fetch --ids "${_id}")
  endif()
  set_tests_properties("${_test}" PROPERTIES
    LABELS "conformance;${LUX_CONFORMANCE_ASSET_TAGS_${_id}}"
    FIXTURES_SETUP "${_test}")
  if(NOT LUX_CONFORMANCE_ASSETS
      OR (_id STREQUAL _long_rate_clip AND NOT LUX_CONFORMANCE_LONG_TESTS))
    set_tests_properties("${_test}" PROPERTIES DISABLED TRUE)
  endif()
endforeach()

if(LUX_CONFORMANCE_ASSETS AND TARGET lux-cli AND LUX_PORT STREQUAL "desktop"
    AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
  add_test(NAME conformance.desktop_playback.frame-numbered-h264-mp4
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/desktop_playback.py"
      "${_assets}" "$<TARGET_FILE:lux-cli>")
  set_tests_properties(conformance.desktop_playback.frame-numbered-h264-mp4
    PROPERTIES
      LABELS "conformance"
      FIXTURES_REQUIRED "conformance.asset.frame-numbered-h264-mp4"
      TIMEOUT 40)
  foreach(_transport IN ITEMS file http https)
    lux_add_test(NAME "conformance.desktop_playback.frame-numbered-h264-mp4.${_transport}"
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/desktop_playback.py"
        "${_assets}" "$<TARGET_FILE:lux-cli>" --transport "${_transport}"
      LABELS conformance
      PROPERTIES
        FIXTURES_REQUIRED "conformance.asset.frame-numbered-h264-mp4"
        TIMEOUT 300)
  endforeach()
  foreach(_transport IN ITEMS file http https)
    lux_add_test(NAME "conformance.desktop_playback.av-sync-flash-beep-h264-aac-mp4.${_transport}"
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/desktop_playback.py"
        "${_assets}" "$<TARGET_FILE:lux-cli>"
        --asset-id av-sync-flash-beep-h264-aac-mp4
        --transport "${_transport}"
      LABELS conformance
      PROPERTIES
        FIXTURES_REQUIRED "conformance.asset.av-sync-flash-beep-h264-aac-mp4"
        TIMEOUT 300)
  endforeach()
  if(LUX_BUILD_UI)
    add_test(NAME conformance.desktop_playback.frame-numbered-h264-mp4.windowed
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/desktop_playback.py"
        "${_assets}" "$<TARGET_FILE:lux-cli>" --windowed)
    set_tests_properties(conformance.desktop_playback.frame-numbered-h264-mp4.windowed
      PROPERTIES
        LABELS "conformance"
        FIXTURES_REQUIRED "conformance.asset.frame-numbered-h264-mp4"
        SKIP_RETURN_CODE 77
        TIMEOUT 40)
  endif()

  foreach(_scheme IN ITEMS template timeline list base)
    set(_id "dash-generated-segment-${_scheme}")
    lux_add_test(NAME "conformance.dash_playback.${_id}"
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/dash_playback.py"
        "${_assets}" "$<TARGET_FILE:lux-cli>" "${_id}" --duration 2
      LABELS conformance
      PROPERTIES FIXTURES_REQUIRED "conformance.asset.${_id}" TIMEOUT 90)
  endforeach()

  function(lux_add_remote_dash_test id start duration)
    lux_add_test(NAME "conformance.dash_playback.${id}"
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/dash_playback.py"
        "${_assets}" "$<TARGET_FILE:lux-cli>" "${id}"
        --remote-start "${start}" --duration "${duration}" ${ARGN}
      LABELS conformance network
      PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)
  endfunction()

  lux_add_remote_dash_test(dashif-testvector-segmentbase 645 653.781333 --audio-only)
  lux_add_remote_dash_test(dashif-testvector-segmenttemplate-number 586 594)
  lux_add_remote_dash_test(dashif-testvector-segmenttimeline 586 594)
  lux_add_remote_dash_test(dashif-testvector-multi-period 586 594)
  set(_live_id dashif-livesim2-testpic-2s-multi-period-live)
  lux_add_test(NAME "conformance.dash_playback.${_live_id}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/dash_playback.py"
      "${_assets}" "$<TARGET_FILE:lux-cli>" "${_live_id}" --live-periods
    LABELS conformance network
    PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 460)
  if(TARGET desktop_ui_golden_test)
    lux_add_test(NAME conformance.dash_playback.dashif-livesim2-testpic-2s-stpp
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/dash_stpp_playback.py"
        "$<TARGET_FILE:desktop_ui_golden_test>"
      LABELS conformance network
      PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180 RESOURCE_LOCK lux_display_link_window)
  endif()
endif()

if(LUX_CONFORMANCE_ASSETS AND TARGET lux-cli AND LUX_PORT STREQUAL "desktop"
    AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
  foreach(_id IN LISTS LUX_CONFORMANCE_ASSET_IDS)
    if(NOT "stamped" IN_LIST LUX_CONFORMANCE_ASSET_TAGS_${_id}
        OR _id STREQUAL _long_rate_clip)
      continue()
    endif()
    if("progressive" IN_LIST LUX_CONFORMANCE_ASSET_TAGS_${_id})
      set(_transports file)
    else()
      set(_transports http)
    endif()
    foreach(_transport IN LISTS _transports)
      lux_add_test(NAME "conformance.desktop_playback.${_id}.${_transport}"
        COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/desktop_playback.py"
          "${_assets}" "$<TARGET_FILE:lux-cli>"
          --asset-id "${_id}"
          --transport "${_transport}"
        LABELS conformance
        PROPERTIES
          FIXTURES_REQUIRED "conformance.asset.${_id}"
          TIMEOUT 300)
    endforeach()
  endforeach()
endif()

set(_evidence_playback "${CMAKE_CURRENT_SOURCE_DIR}/evidence_playback.py")
set(_evidence_runs "${CMAKE_CURRENT_BINARY_DIR}/evidence-runs")

set(_seek_scenarios "${CMAKE_CURRENT_BINARY_DIR}/evidence-scenarios")
set(_make_seek_scenario "${CMAKE_SOURCE_DIR}/tools/evidence/make_seek_scenario.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${_make_seek_scenario}")

function(lux_make_seek_scenario NAME)
  cmake_parse_arguments(PARSE_ARGV 1 _seek
    "STORM;PAUSED" "SEED;COUNT;DURATION_US;MODE;SETTLE_MS;OUT_VAR" "")
  if(_seek_UNPARSED_ARGUMENTS OR _seek_KEYWORDS_MISSING_VALUES
      OR NOT DEFINED _seek_SEED OR NOT _seek_COUNT OR NOT _seek_DURATION_US
      OR NOT _seek_OUT_VAR)
    message(FATAL_ERROR
      "lux_make_seek_scenario needs SEED, COUNT, DURATION_US and OUT_VAR: ${ARGN}")
  endif()
  set(_file "${_seek_scenarios}/${NAME}.json")
  set(_arguments --seed "${_seek_SEED}" --count "${_seek_COUNT}"
    --duration-us "${_seek_DURATION_US}" --output "${_file}")
  if(_seek_MODE)
    list(APPEND _arguments --mode "${_seek_MODE}")
  endif()
  if(_seek_SETTLE_MS)
    list(APPEND _arguments --settle-ms "${_seek_SETTLE_MS}")
  endif()
  if(_seek_STORM)
    list(APPEND _arguments --storm)
  endif()
  if(_seek_PAUSED)
    list(APPEND _arguments --paused)
  endif()
  file(MAKE_DIRECTORY "${_seek_scenarios}")
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${_make_seek_scenario}" ${_arguments}
    RESULT_VARIABLE _status
    ERROR_VARIABLE _error)
  if(NOT _status EQUAL 0)
    message(FATAL_ERROR "lux_make_seek_scenario(${NAME}) failed: ${_error}")
  endif()
  set(${_seek_OUT_VAR} "${_file}" PARENT_SCOPE)
endfunction()

function(lux_add_evidence_test)
  cmake_parse_arguments(PARSE_ARGV 0 _evidence
    "NO_END;PLAIN_MANIFEST;WINDOWED" "NAME;CLIP;SCENARIO;CHECK_SEEKS;STREAM_SEQUENCE;FRAMES_PER_SEGMENT;VIDEO_SWITCH_MAX_US;CLOCK_RATE_MILLIONTHS;FAULT;FROM;TIMEOUT;ATTEMPTS"
    "REQUIRE;ALLOW;SET;EXPECT_FAILED;REQUIRE_HTTP_GET")
  if(_evidence_UNPARSED_ARGUMENTS OR _evidence_KEYWORDS_MISSING_VALUES
      OR NOT _evidence_NAME OR NOT _evidence_CLIP OR NOT _evidence_REQUIRE)
    message(FATAL_ERROR
      "lux_add_evidence_test needs NAME, CLIP and REQUIRE: ${ARGN}")
  endif()
  if(NOT _evidence_CLIP IN_LIST LUX_CONFORMANCE_ASSET_IDS)
    message(FATAL_ERROR
      "lux_add_evidence_test: ${_evidence_CLIP} is not in the conformance manifest")
  endif()
  set(_properties "")
  if(NOT _evidence_ATTEMPTS)
    set(_evidence_ATTEMPTS 3)
  endif()
  if(NOT _evidence_ATTEMPTS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "lux_add_evidence_test: ATTEMPTS must be a positive integer")
  endif()
  if(NOT _evidence_TIMEOUT)
    set(_evidence_TIMEOUT 150)
  endif()
  if(NOT _evidence_TIMEOUT MATCHES "^[1-9][0-9]*$" OR _evidence_TIMEOUT LESS_EQUAL 30)
    message(FATAL_ERROR "lux_add_evidence_test: TIMEOUT must be an integer above 30 seconds")
  endif()
  math(EXPR _player_timeout "${_evidence_TIMEOUT} - 30")
  set(_ctest_timeout "${_evidence_TIMEOUT}")
  set(_test "conformance.evidence.${_evidence_CLIP}.${_evidence_NAME}")
  set(_output "${_evidence_runs}/${_evidence_CLIP}.${_evidence_NAME}")
  list(JOIN _evidence_REQUIRE "," _require)
  set(_command "${Python3_EXECUTABLE}" "${_evidence_playback}"
    --output "${_output}" --require "${_require}")
  foreach(_allow IN LISTS _evidence_ALLOW)
    list(APPEND _command --allow "${_allow}")
  endforeach()
  foreach(_resource IN LISTS _evidence_REQUIRE_HTTP_GET)
    list(APPEND _command --require-http-get "${_resource}")
  endforeach()
  if(DEFINED _evidence_CLOCK_RATE_MILLIONTHS)
    list(APPEND _command --clock-rate-millionths "${_evidence_CLOCK_RATE_MILLIONTHS}")
  endif()
  if(_evidence_FAULT)
    if(DEFINED _evidence_STREAM_SEQUENCE)
      message(FATAL_ERROR
        "lux_add_evidence_test(${_test}): STREAM_SEQUENCE needs a playback run")
    endif()
    if(DEFINED _evidence_VIDEO_SWITCH_MAX_US)
      message(FATAL_ERROR
        "lux_add_evidence_test(${_test}): VIDEO_SWITCH_MAX_US needs a playback run")
    endif()
    if(_evidence_WINDOWED)
      message(FATAL_ERROR "lux_add_evidence_test(${_test}): WINDOWED needs playback")
    endif()
    if(NOT _evidence_FROM OR NOT _evidence_EXPECT_FAILED)
      message(FATAL_ERROR
        "lux_add_evidence_test(${_test}): FAULT needs FROM and EXPECT_FAILED")
    endif()
    list(JOIN _evidence_EXPECT_FAILED "," _expect_failed)
    set(_from "conformance.evidence.${_evidence_CLIP}.${_evidence_FROM}")
    list(APPEND _command
      --from-run "${_evidence_runs}/${_evidence_CLIP}.${_evidence_FROM}"
      --fault "${_evidence_FAULT}" --expect-failed "${_expect_failed}")
    set(_fixtures_required "${_from}")
  else()
    list(APPEND _command
      --assets "${_assets}" --lux-cli "$<TARGET_FILE:lux-cli>"
      --clip "${_evidence_CLIP}" --timeout "${_player_timeout}"
      --attempts "${_evidence_ATTEMPTS}")
    if(_evidence_WINDOWED)
      list(APPEND _command --windowed)
    endif()
    foreach(_setting IN LISTS _evidence_SET)
      list(APPEND _command --set "${_setting}")
    endforeach()
    if(_evidence_NO_END)
      list(APPEND _command --no-end)
    endif()
    if(_evidence_CHECK_SEEKS)
      list(APPEND _command --check-seeks "${_evidence_CHECK_SEEKS}")
    endif()
    if(DEFINED _evidence_STREAM_SEQUENCE)
      list(APPEND _command --stream-sequence "${_evidence_STREAM_SEQUENCE}"
        --frames-per-segment "${_evidence_FRAMES_PER_SEGMENT}")
    endif()
    if(DEFINED _evidence_VIDEO_SWITCH_MAX_US)
      list(APPEND _command --video-switch-max-us "${_evidence_VIDEO_SWITCH_MAX_US}")
    endif()
    if(_evidence_SCENARIO)
      if(IS_ABSOLUTE "${_evidence_SCENARIO}")
        list(APPEND _command --scenario "${_evidence_SCENARIO}")
      else()
        list(APPEND _command --scenario
          "${CMAKE_CURRENT_SOURCE_DIR}/${_evidence_SCENARIO}")
      endif()
    endif()
    if(_evidence_PLAIN_MANIFEST)
      list(APPEND _command --transport http-plain)
    elseif("progressive" IN_LIST LUX_CONFORMANCE_ASSET_TAGS_${_evidence_CLIP})
      list(APPEND _command --transport file)
    else()
      list(APPEND _command --transport http)
    endif()
    set(_fixtures_required "conformance.asset.${_evidence_CLIP}")
    set(_properties RESOURCE_LOCK lux_evidence_playback)
    math(EXPR _ctest_timeout "${_evidence_TIMEOUT} * ${_evidence_ATTEMPTS}")
  endif()
  lux_add_test(NAME "${_test}"
    COMMAND ${_command}
    LABELS conformance
    PROPERTIES
      FIXTURES_REQUIRED "${_fixtures_required}"
      FIXTURES_SETUP "${_test}"
      TIMEOUT "${_ctest_timeout}"
      ${_properties})
  if(_evidence_WINDOWED)
    set_property(TEST "${_test}" PROPERTY SKIP_RETURN_CODE 77)
    set_property(TEST "${_test}" APPEND PROPERTY RESOURCE_LOCK lux_display_link_window)
  endif()
endfunction()

if(LUX_CONFORMANCE_ASSETS AND TARGET lux-cli AND LUX_PORT STREQUAL "desktop"
    AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
  lux_add_evidence_test(NAME headless_plain CLIP stamped-ladder-hls-ts PLAIN_MANIFEST
    REQUIRE C0 C1 C2 C10 C11)
  set(_windowed_plain_rules C0 C2 C10 C11)
  set(_windowed_plain_drop_allowance dropped_frames=2)
  if(LUX_BUILD_UI)
    lux_add_evidence_test(NAME windowed_plain CLIP stamped-ladder-hls-ts PLAIN_MANIFEST
      WINDOWED REQUIRE ${_windowed_plain_rules} ALLOW "${_windowed_plain_drop_allowance}")
  endif()
  set(_ffprobe ffprobe)
  if(DEFINED ENV{FFPROBE})
    set(_ffprobe "$ENV{FFPROBE}")
  endif()
  execute_process(COMMAND "${_ffprobe}" -hide_banner -demuxers
    OUTPUT_VARIABLE _ffprobe_demuxers ERROR_QUIET)
  if(_ffprobe_demuxers MATCHES "[ \t]D[ \t]+dash[ \t]")
    lux_add_evidence_test(NAME headless_plain CLIP stamped-ladder-dash PLAIN_MANIFEST
      REQUIRE C0 C1 C2 C10 C11)
    lux_add_evidence_test(NAME select_audio CLIP stamped-audio-languages-dash
      SCENARIO scenarios/select-spanish-audio.json
      REQUIRE C0 C1 C2 C5 C6 C7 C10 C11
      SET tracks.audio.preferred_languages=en
      REQUIRE_HTTP_GET chunk-stream1-00001.m4s chunk-stream2-00003.m4s)
    if(LUX_BUILD_UI)
      lux_add_evidence_test(NAME windowed_plain CLIP stamped-ladder-dash PLAIN_MANIFEST
        WINDOWED REQUIRE ${_windowed_plain_rules} ALLOW "${_windowed_plain_drop_allowance}")
    endif()
  else()
    message(STATUS "DASH plain-manifest evidence requires an ffprobe with the DASH demuxer")
  endif()
  set(_play_through_rules C0 C1 C2 C4 C5 C6 C7 C10 C11 C12 C13)
  set(_headless_clock_rate_ppm 70000)
  set(_headless_long_clock_rate_ppm 100000)
  set(_sixty_fps_lateness_us 33333)
  set(_rebase_audio_overlap_frames 1792)
  foreach(_id IN ITEMS
      stamped-h264-aac-mp4
      stamped-h264-aac-ts
      stamped-vp9-opus-webm
      stamped-h264-aac-bframes-mp4)
    lux_add_evidence_test(NAME play_through CLIP "${_id}"
      REQUIRE ${_play_through_rules}
      ALLOW clock_rate_ppm=${_headless_clock_rate_ppm})
  endforeach()
  lux_add_evidence_test(NAME play_through CLIP stamped-h264-aac-60fps-mp4
    REQUIRE ${_play_through_rules}
    ALLOW clock_rate_ppm=${_headless_clock_rate_ppm}
      lateness_us=${_sixty_fps_lateness_us})
  lux_add_evidence_test(NAME play_through CLIP stamped-rebase-hls-ts
    REQUIRE ${_play_through_rules}
    ALLOW clock_rate_ppm=${_headless_clock_rate_ppm}
      skipped_audio_frames=${_rebase_audio_overlap_frames})
  set(_rate_clips stamped-h264-aac-mp4)
  if(LUX_CONFORMANCE_LONG_TESTS)
    list(APPEND _rate_clips "${_long_rate_clip}")
  endif()
  foreach(_id IN LISTS _rate_clips)
    set(_clock_rate_ppm ${_headless_clock_rate_ppm})
    set(_timing "")
    if(_id STREQUAL _long_rate_clip)
      set(_clock_rate_ppm ${_headless_long_clock_rate_ppm})
      set(_timing TIMEOUT 1500 ATTEMPTS 1)
    endif()
    lux_add_evidence_test(NAME half_speed CLIP "${_id}"
      SCENARIO scenarios/half-speed.json CLOCK_RATE_MILLIONTHS 500000
      REQUIRE C0 C5 C7 C10 C12 C13
      ALLOW clock_rate_ppm=${_clock_rate_ppm} ${_timing})
    lux_add_evidence_test(NAME double_speed CLIP "${_id}"
      SCENARIO scenarios/double-speed.json CLOCK_RATE_MILLIONTHS 2000000
      REQUIRE C0 C5 C7 C10 C12 C13
      ALLOW clock_rate_ppm=${_clock_rate_ppm} ${_timing})
  endforeach()
  lux_add_evidence_test(NAME accurate_seek_mid_frame CLIP stamped-h264-aac-mp4
    SCENARIO scenarios/accurate-seek-mid-frame.json CHECK_SEEKS all
    REQUIRE C0 C3 C8)
  foreach(_id IN ITEMS stamped-ladder-hls-ts stamped-ladder-hls-fmp4)
    lux_add_evidence_test(NAME accurate_seek_mid_frame CLIP "${_id}"
      SCENARIO scenarios/accurate-seek-mid-frame-ladder.json CHECK_SEEKS all
      REQUIRE C0 C3 C8)
  endforeach()
  set(_manual_switch_settings
    abr.enabled=false buffer.forward_goal_ms=8000 buffer.start_threshold_ms=250)
  set(_manual_switch_rules C0 C1 C2 C5 C7 C10 C11 C14)
  lux_add_evidence_test(NAME manual_quality_switch CLIP stamped-ladder-separate-hls-fmp4
    SCENARIO scenarios/manual-quality-switch.json VIDEO_SWITCH_MAX_US 4000000
    SET ${_manual_switch_settings} REQUIRE ${_manual_switch_rules} C15)
  lux_add_evidence_test(NAME manual_quality_switch_near_end CLIP stamped-ladder-separate-hls-fmp4
    SCENARIO scenarios/manual-quality-switch-near-end.json
    SET ${_manual_switch_settings} REQUIRE ${_manual_switch_rules})
  foreach(_id IN ITEMS stamped-ladder-dash
      stamped-ladder-separate-hls-ts stamped-ladder-separate-hls-fmp4)
    lux_add_evidence_test(NAME switch_every_segment CLIP "${_id}"
      SCENARIO scenarios/switch-at-every-boundary-ladder.json
      STREAM_SEQUENCE 0,1,2,0,1 FRAMES_PER_SEGMENT 60
      SET abr.enabled=false buffer.forward_goal_ms=1000 buffer.start_threshold_ms=250
      REQUIRE C0 C1 C2 C5 C11 C14
      ALLOW clock_rate_ppm=${_headless_clock_rate_ppm})
  endforeach()
  foreach(_id IN ITEMS stamped-ladder-hls-ts stamped-ladder-hls-fmp4)
    lux_add_evidence_test(NAME rendition_records CLIP "${_id}"
      REQUIRE C0 C1 C5 C11 C14
      ALLOW clock_rate_ppm=${_headless_clock_rate_ppm})
  endforeach()
  lux_add_evidence_test(NAME dropped_frame CLIP stamped-h264-aac-mp4
    FROM play_through FAULT drop-frame EXPECT_FAILED C1 C2
    REQUIRE ${_play_through_rules}
    ALLOW clock_rate_ppm=${_headless_clock_rate_ppm})
  lux_add_evidence_test(NAME duplicated_frame CLIP stamped-h264-aac-mp4
    FROM play_through FAULT duplicate-frame EXPECT_FAILED C1
    REQUIRE ${_play_through_rules}
    ALLOW clock_rate_ppm=${_headless_clock_rate_ppm})
  lux_add_evidence_test(NAME audio_gap CLIP stamped-h264-aac-mp4
    FROM play_through FAULT audio-gap EXPECT_FAILED C7
    REQUIRE ${_play_through_rules}
    ALLOW clock_rate_ppm=${_headless_clock_rate_ppm})
endif()

if(LUX_CONFORMANCE_ASSETS AND TARGET lux-cli AND LUX_PORT STREQUAL "desktop"
    AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
  set(_seek_settle_ms 75)
  set(_seek_range_us 9000000)
  lux_make_seek_scenario(accurate-paused SEED 1 COUNT 200
    DURATION_US ${_seek_range_us} SETTLE_MS ${_seek_settle_ms} PAUSED
    OUT_VAR _accurate_paused)
  lux_make_seek_scenario(accurate-playing SEED 2 COUNT 200
    DURATION_US ${_seek_range_us} SETTLE_MS ${_seek_settle_ms}
    OUT_VAR _accurate_playing)
  lux_make_seek_scenario(accurate-paused-ts SEED 1 COUNT 200
    DURATION_US ${_seek_range_us} SETTLE_MS 200 PAUSED
    OUT_VAR _accurate_paused_ts)
  lux_make_seek_scenario(fast-paused SEED 3 COUNT 100
    DURATION_US ${_seek_range_us} SETTLE_MS ${_seek_settle_ms} MODE fast PAUSED
    OUT_VAR _fast_paused)
  lux_make_seek_scenario(fast-paused-ts SEED 3 COUNT 100
    DURATION_US ${_seek_range_us} SETTLE_MS 200 MODE fast PAUSED
    OUT_VAR _fast_paused_ts)
  lux_make_seek_scenario(storm-paused SEED 4 COUNT 100
    DURATION_US ${_seek_range_us} SETTLE_MS 400 STORM PAUSED
    OUT_VAR _storm_paused)
  lux_make_seek_scenario(accurate-paced SEED 7 COUNT 12
    DURATION_US ${_seek_range_us} SETTLE_MS 400
    OUT_VAR _accurate_paced)
  foreach(_id IN ITEMS
      stamped-h264-aac-mp4
      stamped-h264-aac-ts
      stamped-ladder-hls-ts
      stamped-ladder-hls-fmp4
      stamped-ladder-dash)
    lux_add_evidence_test(NAME seek_paced_accurate_frames CLIP "${_id}"
      SCENARIO "${_accurate_paced}" CHECK_SEEKS all NO_END ATTEMPTS 1
      REQUIRE C0 C3 C4 C10 C12)
  endforeach()
  foreach(_id IN ITEMS stamped-h264-aac-mp4 stamped-vp9-opus-webm)
    lux_add_evidence_test(NAME seek_random_accurate_frames CLIP "${_id}"
      SCENARIO "${_accurate_paused}" CHECK_SEEKS all NO_END
      REQUIRE C0 C3 C4 C10 C12
      ALLOW replaced_seeks=60)
    lux_add_evidence_test(NAME seek_random_fast_frames CLIP "${_id}"
      SCENARIO "${_fast_paused}" CHECK_SEEKS all NO_END
      REQUIRE C0 C3 C4 C10 C12
      ALLOW replaced_seeks=30)
    lux_add_evidence_test(NAME seek_storm_frames CLIP "${_id}"
      SCENARIO "${_storm_paused}" CHECK_SEEKS last NO_END
      REQUIRE C0 C3 C4 C10
      ALLOW replaced_seeks=99)
  endforeach()
  lux_add_evidence_test(NAME seek_random_accurate_frames CLIP stamped-h264-aac-ts
    SCENARIO "${_accurate_paused_ts}" CHECK_SEEKS all NO_END
    REQUIRE C0 C3 C4 C10 C12
    ALLOW replaced_seeks=0)
  lux_add_evidence_test(NAME seek_random_fast_frames CLIP stamped-h264-aac-ts
    SCENARIO "${_fast_paused_ts}" CHECK_SEEKS all NO_END
    REQUIRE C0 C3 C4 C10 C12
    ALLOW replaced_seeks=0)
  lux_add_evidence_test(NAME seek_random_fast_nearest_frames CLIP stamped-h264-aac-ts
    SCENARIO "${_fast_paused_ts}" CHECK_SEEKS all NO_END
    SET playback.seek.fast_mode_snap=nearest
    REQUIRE C0 C3 C4 C10 C12
    ALLOW replaced_seeks=0)
  lux_add_evidence_test(NAME seek_storm_frames CLIP stamped-h264-aac-ts
    SCENARIO "${_storm_paused}" CHECK_SEEKS last NO_END
    REQUIRE C0 C3 C4 C10
    ALLOW replaced_seeks=99)
  foreach(_id IN ITEMS
      stamped-h264-aac-mp4
      stamped-h264-aac-ts
      stamped-vp9-opus-webm)
    lux_add_evidence_test(NAME seek_random_accurate_audio CLIP "${_id}"
      SCENARIO "${_accurate_playing}" CHECK_SEEKS all NO_END
      REQUIRE C0 C4 C8 C10 C12
      ALLOW replaced_seeks=20)
  endforeach()
endif()

if(LUX_CONFORMANCE_ASSETS AND TARGET lux-cli AND LUX_PORT STREQUAL "desktop"
    AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
  foreach(_id IN ITEMS apple-bipbop-advanced-fmp4-hls dashif-testvector-segmenttemplate-number)
    if(_id STREQUAL "apple-bipbop-advanced-fmp4-hls")
      set(_suite apple_hls)
    else()
      set(_suite dash_playback)
    endif()
    lux_add_test(NAME "conformance.${_suite}.${_id}.quality_switch"
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/remote_quality_switch.py"
        "${_id}" "$<TARGET_FILE:lux-cli>"
      LABELS conformance network slow
      PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL TRUE TIMEOUT 120)
  endforeach()
  foreach(_id IN ITEMS apple-bipbop-advanced-ts-hls apple-bipbop-advanced-fmp4-hls apple-bipbop-basic-16x9-hls)
    lux_add_test(NAME "conformance.apple_hls.${_id}"
      COMMAND "${Python3_EXECUTABLE}" "${_conformance_tools}/apple_hls_playback.py"
        "$<TARGET_FILE:lux-cli>" "${_id}"
      LABELS conformance network slow
      PROPERTIES
        SKIP_RETURN_CODE 77
        RUN_SERIAL TRUE
        TIMEOUT 1800)
  endforeach()
endif()

if(LUX_CONFORMANCE_ASSETS AND TARGET frame_stamp_tool)
  foreach(_id IN LISTS LUX_CONFORMANCE_ASSET_IDS)
    if(NOT "stamped" IN_LIST LUX_CONFORMANCE_ASSET_TAGS_${_id}
        OR (_id STREQUAL _long_rate_clip AND NOT LUX_CONFORMANCE_LONG_TESTS))
      continue()
    endif()
    lux_add_test(NAME "conformance.stamps.${_id}"
      COMMAND "${Python3_EXECUTABLE}" "${_conformance_tools}/verify_stamps.py"
        --tool "$<TARGET_FILE:frame_stamp_tool>" --ids "${_id}"
      LABELS conformance
      PROPERTIES
        FIXTURES_REQUIRED "conformance.asset.${_id}"
        SKIP_RETURN_CODE 77
        TIMEOUT 300)
    lux_add_test(NAME "conformance.stamps.${_id}.scaled"
      COMMAND "${Python3_EXECUTABLE}" "${_conformance_tools}/verify_stamps.py"
        --tool "$<TARGET_FILE:frame_stamp_tool>" --ids "${_id}" --scale 320x180
      LABELS conformance
      PROPERTIES
        FIXTURES_REQUIRED "conformance.asset.${_id}"
        SKIP_RETURN_CODE 77
        TIMEOUT 300)
  endforeach()
endif()

if(LUX_CONFORMANCE_ASSETS AND TARGET ffmpeg_decoder_conformance_test)
  foreach(_id IN ITEMS
      itu-h264-high-8bit-420
      itu-h265-main-8bit-420
      itu-h265-main10-10bit-420)
    add_test(NAME "conformance.decode.${_id}"
      COMMAND "${Python3_EXECUTABLE}" "${_conformance_tools}/decode_vectors.py"
        --id "${_id}"
        --test-executable "$<TARGET_FILE:ffmpeg_decoder_conformance_test>")
    set_tests_properties("conformance.decode.${_id}" PROPERTIES
      LABELS "conformance;itu-conformance")
  endforeach()
endif()

add_test(NAME conformance_manifest_validation
  COMMAND "${Python3_EXECUTABLE}" "${_assets}" validate)
add_test(NAME conformance_attribution_current
  COMMAND "${Python3_EXECUTABLE}" "${_assets}" attribution --check)
add_test(NAME conformance_tools_unittests
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${_conformance_tools}" -p "test_*.py")
add_test(NAME conformance_desktop_playback_unittests
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_desktop_playback.py")
add_test(NAME conformance_dash_playback_unittests
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_dash_playback.py")
add_test(NAME conformance_remote_quality_switch_unittests
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_remote_quality_switch.py")
add_test(NAME conformance_evidence_playback_unittests
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_evidence_playback.py")
add_test(NAME conformance_tag_labels
  COMMAND "${Python3_EXECUTABLE}" "${_assets}" check-labels
    --ctest "${CMAKE_CTEST_COMMAND}"
    --build-dir "${PROJECT_BINARY_DIR}"
    --config "$<CONFIG>"
    --combination progressive,h264)
set_tests_properties(
  conformance_manifest_validation conformance_attribution_current
  conformance_tools_unittests conformance_desktop_playback_unittests
  conformance_dash_playback_unittests conformance_remote_quality_switch_unittests
  conformance_evidence_playback_unittests conformance_tag_labels
  PROPERTIES LABELS conformance_tools)
