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
  if(NOT LUX_CONFORMANCE_ASSETS)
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
endif()

if(LUX_CONFORMANCE_ASSETS AND TARGET lux-cli AND LUX_PORT STREQUAL "desktop"
    AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
  foreach(_id IN LISTS LUX_CONFORMANCE_ASSET_IDS)
    if(NOT "stamped" IN_LIST LUX_CONFORMANCE_ASSET_TAGS_${_id})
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

if(LUX_CONFORMANCE_ASSETS AND TARGET lux-cli AND LUX_PORT STREQUAL "desktop"
    AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
  set(_periods_id dashif-livesim2-testpic-2s-multi-period-live)
  lux_add_test(NAME "conformance.dash_periods.${_periods_id}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/dash_periods.py"
      "$<TARGET_FILE:lux-cli>" --asset-id "${_periods_id}"
      --output "${CMAKE_CURRENT_BINARY_DIR}/dash_periods"
    LABELS conformance
    PROPERTIES
      SKIP_RETURN_CODE 77
      TIMEOUT 600)
endif()

if(LUX_CONFORMANCE_ASSETS AND TARGET frame_stamp_tool)
  foreach(_id IN LISTS LUX_CONFORMANCE_ASSET_IDS)
    if(NOT "stamped" IN_LIST LUX_CONFORMANCE_ASSET_TAGS_${_id})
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
add_test(NAME conformance_dash_periods_unittests
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}" -p "test_dash_periods.py")
add_test(NAME conformance_tag_labels
  COMMAND "${Python3_EXECUTABLE}" "${_assets}" check-labels
    --ctest "${CMAKE_CTEST_COMMAND}"
    --build-dir "${PROJECT_BINARY_DIR}"
    --config "$<CONFIG>"
    --combination progressive,h264)
set_tests_properties(
  conformance_manifest_validation conformance_attribution_current
  conformance_tools_unittests conformance_desktop_playback_unittests
  conformance_dash_periods_unittests conformance_tag_labels
  PROPERTIES LABELS conformance_tools)
