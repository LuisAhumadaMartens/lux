find_package(Python3 COMPONENTS Interpreter REQUIRED)

if(CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux)$")
  lux_add_test(NAME lux_c_abi_stability
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/ci/check_c_abi.py"
      --library "$<TARGET_FILE:umbra_c_api>" --version "${PROJECT_VERSION}"
    LABELS integration)
endif()

lux_add_test(NAME android_elf_alignment_unit
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${PROJECT_SOURCE_DIR}/tools/android" -p "test_*.py"
  LABELS unit)

add_test(NAME shared_icons_codegen
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/icons/generate.py" --check)
add_test(NAME shared_icons_golden
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/icons/test_icons.py")
add_test(NAME shared_icons_literal_lint
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/icons/check_literals.py")

add_test(NAME swift_ad_timeline_cases
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/apple/ad_timeline_cases.py" --check)
add_test(NAME swift_ad_timeline_cases_generator
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${PROJECT_SOURCE_DIR}/tools/apple" -p "test_ad_timeline_cases.py")
add_test(NAME swift_event_trace_cases
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/apple/event_trace_cases.py" --check)
add_test(NAME swift_event_trace_cases_generator
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${PROJECT_SOURCE_DIR}/tools/apple" -p "test_event_trace_cases.py")

find_program(LUX_NODE_EXECUTABLE NAMES node)
if(LUX_NODE_EXECUTABLE)
  lux_add_test(NAME web_output_selection_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/output_selection.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_bindings_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/bindings.test.mjs"
    LABELS unit)
  lux_add_test(NAME ad_timeline_fixture_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/test/api_conformance/ad_timeline_fixture.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_ui_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/lux_ui.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_frame_stamp_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/frame_stamp.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_evidence_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/evidence.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_eme_bridge_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/eme_bridge.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_source_buffer_queue_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/source_buffer_queue.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_media_source_driver_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/media_source_driver.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_settings_panel_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/settings_panel.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_ui_format_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/ui_format.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_theme_fonts_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/theme_fonts.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_theme_values_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/theme_values.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_theme_motion_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/theme_motion.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_player_element_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/lux_player_element.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_presentation_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/presentation.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_ambient_fill_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/ambient_fill.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_glass_surface_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/glass_surface.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_swipe_gesture_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/swipe_gesture.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_timecode_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/timecode.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_caption_layer_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/caption_layer.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_caption_mirror_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/caption_mirror.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_ima_dai_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/lux_ima_dai.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_ima_ads_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/lux_ima_ads.test.mjs"
      "${PROJECT_SOURCE_DIR}/web/lux_ima_ads_bridge.test.mjs"
      "${PROJECT_SOURCE_DIR}/web/lux_ima_ads_session.test.mjs"
      "${PROJECT_SOURCE_DIR}/web/ima_layering_probe.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_captions_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/web/lux_captions.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_type_declarations_test
    COMMAND "${LUX_NODE_EXECUTABLE}" --test
      "${PROJECT_SOURCE_DIR}/tools/web/types/check.test.mjs"
    LABELS unit)
  lux_add_test(NAME web_bindings_copy_benchmark
    COMMAND "${LUX_NODE_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/web/bindings.copy-benchmark.mjs"
    LABELS benchmark)
endif()

lux_add_test(NAME web_bindings_codegen_test
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/web/generate_bindings.py" --check
  LABELS unit)

lux_add_test(NAME kotlin_bindings_coverage_test
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/android/kotlin_coverage.py" --check
  LABELS unit)

lux_add_test(NAME kotlin_reference_test
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/android/kotlin_reference.py" --check
  LABELS unit)

lux_add_test(NAME web_bindings_coverage_test
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/web/js_coverage.py" --check
    "${PROJECT_SOURCE_DIR}/docs/api/typescript/bindings-coverage.md"
  LABELS unit)

lux_add_test(NAME web_bindings_coverage_tool_test
  COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${PROJECT_SOURCE_DIR}/tools/web" -p "test_js_coverage.py"
  LABELS unit)

add_executable(umbra_base_smoke_test umbra_base_smoke_test.cc)
target_link_libraries(umbra_base_smoke_test PRIVATE
  umbra::base GTest::gtest_main)
lux_target_options(umbra_base_smoke_test)
gtest_discover_tests(umbra_base_smoke_test
  TEST_PREFIX "umbra_base_smoke_test.")

set(_manifest_check "${PROJECT_SOURCE_DIR}/cmake/check_vcpkg_manifest.cmake")
add_test(NAME vcpkg_manifest_pinning_test
  COMMAND "${CMAKE_COMMAND}" -P "${_manifest_check}")

function(lux_manifest_fixture name expected)
  add_test(NAME vcpkg_manifest_rejects_${name}
    COMMAND "${CMAKE_COMMAND}"
      "-DLUX_VCPKG_MANIFEST=${CMAKE_CURRENT_SOURCE_DIR}/vcpkg/${name}.json"
      -P "${_manifest_check}")
  set_tests_properties(vcpkg_manifest_rejects_${name} PROPERTIES
    PASS_REGULAR_EXPRESSION "${expected}")
endfunction()
lux_manifest_fixture(short_baseline
  "builtin-baseline must be a full 40-character commit SHA")
lux_manifest_fixture(override
  "overrides need a recorded rationale")
lux_manifest_fixture(unpinned_git_registry
  "registry baseline must be a full 40-character commit SHA")
lux_manifest_fixture(filesystem_registry
  "registry kind 'filesystem' is not allowed")
lux_manifest_fixture(escaping_overlay
  "overlay path '../triplets' must stay inside the repository")
lux_manifest_fixture(ffmpeg_default_features
  "ffmpeg must set default-features to false")
lux_manifest_fixture(ffmpeg_gpl
  "ffmpeg feature 'gpl' is not allowed")

foreach(_dir IN ITEMS CMAKE_INSTALL_LIBDIR CMAKE_INSTALL_INCLUDEDIR)
  cmake_path(SET _normalized NORMALIZE "${${_dir}}")
  if(IS_ABSOLUTE "${${_dir}}" OR _normalized MATCHES "^\\.\\.(/|$)")
    message(FATAL_ERROR
      "${_dir} must be a relative path inside the install prefix when "
      "LUX_BUILD_TESTS is ON because lux_installed_consumer installs "
      "into a private prefix.")
  endif()
endforeach()

set(_consumer_variables
  CMAKE_TOOLCHAIN_FILE VCPKG_CHAINLOAD_TOOLCHAIN_FILE VCPKG_INSTALLED_DIR
  VCPKG_TARGET_TRIPLET
  VCPKG_OVERLAY_TRIPLETS
  CMAKE_CXX_COMPILER CMAKE_CXX_COMPILER_TARGET CMAKE_SYSROOT
  CMAKE_OSX_ARCHITECTURES CMAKE_OSX_DEPLOYMENT_TARGET CMAKE_OSX_SYSROOT
  CMAKE_CXX_FLAGS CMAKE_EXE_LINKER_FLAGS CMAKE_MAKE_PROGRAM absl_DIR)
foreach(_config IN LISTS CMAKE_CONFIGURATION_TYPES CMAKE_BUILD_TYPE)
  string(TOUPPER "${_config}" _config)
  list(APPEND _consumer_variables
    CMAKE_CXX_FLAGS_${_config} CMAKE_EXE_LINKER_FLAGS_${_config})
endforeach()
list(REMOVE_DUPLICATES _consumer_variables)

set(_consumer_cache "")
foreach(_variable IN LISTS _consumer_variables)
  if(DEFINED ${_variable})
    string(APPEND _consumer_cache
      "set(${_variable} [==[${${_variable}}]==] CACHE STRING \"\")\n")
  endif()
endforeach()
set(_consumer_cache_file
  "${CMAKE_CURRENT_BINARY_DIR}/installed-consumer-cache.cmake")
file(WRITE "${_consumer_cache_file}" "${_consumer_cache}")

set(_installed_consumer_command
  "${CMAKE_COMMAND}"
  "-DLUX_BINARY_DIR=${PROJECT_BINARY_DIR}"
  "-DLUX_CONSUMER_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/consumer"
  "-DLUX_CONFIG=$<CONFIG>"
  "-DLUX_GENERATOR=${CMAKE_GENERATOR}"
  "-DLUX_CONSUMER_CACHE=${_consumer_cache_file}"
  "-DLUX_BUILD_UI=${LUX_BUILD_UI}"
  "-DLUX_BUILD_ADS=${LUX_BUILD_ADS}"
  "-DLUX_PORT=${LUX_PORT}"
  "-DLUX_PLAYBACK_FIXTURE=${PROJECT_SOURCE_DIR}/test/fixtures/decode/h264_high_bframes.mp4"
  "-DLUX_LAYERING_ALLOWLIST=${PROJECT_SOURCE_DIR}/tools/layering/allowlist.json")
add_test(NAME lux_installed_consumer
  COMMAND ${_installed_consumer_command}
    "-DLUX_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/installed-consumer"
    "-DLUX_INCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}"
    "-DLUX_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
    "-DLUX_REFERENCE_DOXYFILE=${PROJECT_SOURCE_DIR}/tools/cpp-reference/Doxyfile"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/installed_consumer.cmake")
add_test(NAME lux_installed_consumer_rejects_unreferenced_header
  COMMAND ${_installed_consumer_command}
    "-DLUX_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/installed-consumer-reference"
    "-DLUX_EXTRA_HEADERS=${CMAKE_CURRENT_SOURCE_DIR}/build/public_header_cxx23"
    "-DLUX_INCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}"
    "-DLUX_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
    "-DLUX_REFERENCE_DOXYFILE=${PROJECT_SOURCE_DIR}/tools/cpp-reference/Doxyfile"
    "-DLUX_EXPECT_REFERENCE_MISMATCH=umbra/fixture/cxx23_only.h"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/installed_consumer.cmake")
add_test(NAME lux_installed_consumer_rejects_abseil_version
  COMMAND ${_installed_consumer_command}
    "-DLUX_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/installed-consumer-abseil-version"
    "-DLUX_EXPECT_ABSL_VERSION=${LUX_ABSL_VERSION}"
    "-DLUX_PRODUCER_ABSL_DIR=${absl_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/installed_consumer.cmake")
add_test(NAME lux_installed_consumer_rejects_cxx23_header
  COMMAND ${_installed_consumer_command}
    "-DLUX_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/installed-consumer-cxx23"
    "-DLUX_EXTRA_HEADERS=${CMAKE_CURRENT_SOURCE_DIR}/build/public_header_cxx23"
    "-DLUX_INCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}"
    "-DLUX_EXPECT_HEADER_FAILURE=umbra/fixture/cxx23_only.h"
    "-DLUX_EXPECT_DIAGNOSTIC=Cxx23OnlyResult"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/installed_consumer.cmake")
add_test(NAME lux_installed_consumer_rejects_abseil_header
  COMMAND ${_installed_consumer_command}
    "-DLUX_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/installed-consumer-abseil"
    "-DLUX_EXTRA_HEADERS=${CMAKE_CURRENT_SOURCE_DIR}/build/public_header_abseil"
    "-DLUX_INCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}"
    "-DLUX_EXPECT_HEADER_FAILURE=umbra/fixture/uses_abseil.h"
    "-DLUX_EXPECT_DIAGNOSTIC=absl/strings/string_view.h"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/installed_consumer.cmake")
set_tests_properties(
  lux_installed_consumer lux_installed_consumer_rejects_abseil_version
  lux_installed_consumer_rejects_unreferenced_header
  lux_installed_consumer_rejects_cxx23_header
  lux_installed_consumer_rejects_abseil_header
  PROPERTIES RESOURCE_LOCK lux_install)

foreach(_extension IN ITEMS hpp hh hxx)
  add_test(NAME lux_installed_consumer_rejects_abseil_${_extension}_header
    COMMAND ${_installed_consumer_command}
      "-DLUX_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/installed-consumer-abseil-${_extension}"
      "-DLUX_EXTRA_HEADERS=${CMAKE_CURRENT_SOURCE_DIR}/build/public_header_abseil_${_extension}"
      "-DLUX_INCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}"
      "-DLUX_EXPECT_HEADER_FAILURE=umbra/fixture/uses_abseil.${_extension}"
      "-DLUX_EXPECT_DIAGNOSTIC=absl/strings/string_view.h"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/installed_consumer.cmake")
  set_tests_properties(
    lux_installed_consumer_rejects_abseil_${_extension}_header
    PROPERTIES RESOURCE_LOCK lux_install)
endforeach()

add_test(NAME lux_toolchain_floor_test
  COMMAND "${CMAKE_COMMAND}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/build/toolchain_floor/toolchain_floor_test.cmake")

set(_cxx_probe_arguments
  -G "${CMAKE_GENERATOR}"
  -C "${_consumer_cache_file}"
  "-DCMAKE_BUILD_TYPE=$<CONFIG>")
add_test(NAME cxx_probe
  COMMAND "${CMAKE_COMMAND}" --fresh ${_cxx_probe_arguments}
    -S "${PROJECT_SOURCE_DIR}/tools/cxx-probe"
    -B "${CMAKE_CURRENT_BINARY_DIR}/cxx-probe")
foreach(_fixture IN ITEMS allowed_failure informative)
  add_test(NAME cxx_probe_fixture_${_fixture}
    COMMAND "${CMAKE_COMMAND}"
      "-DLUX_PROBE_SOURCE_DIR=${PROJECT_SOURCE_DIR}/tools/cxx-probe"
      "-DLUX_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/cxx-probe-fixtures"
      "-DLUX_GENERATOR=${CMAKE_GENERATOR}"
      "-DLUX_CONSUMER_CACHE=${_consumer_cache_file}"
      "-DLUX_FIXTURE=${_fixture}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/build/cxx_probe/cxx_probe_fixture_test.cmake")
endforeach()
set_tests_properties(
  cxx_probe cxx_probe_fixture_allowed_failure cxx_probe_fixture_informative
  PROPERTIES LABELS cxx_probe)

add_subdirectory(build/layering)
if(NOT CMAKE_CROSSCOMPILING)
  add_subdirectory(media)
endif()
add_subdirectory(penumbra_android_audio)
add_subdirectory(penumbra_android_video)
add_subdirectory(penumbra_conformance)
add_subdirectory(penumbra_interface)
if(WIN32 OR (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND LUX_PORT STREQUAL "desktop"))
  add_subdirectory(desktop_pressure)
endif()
if(LUX_PORT STREQUAL "desktop")
  add_subdirectory(penumbra_desktop)

  add_executable(av_sync_capture_runner
    "${PROJECT_SOURCE_DIR}/tools/av_sync/capture_runner.cc"
    "${PROJECT_SOURCE_DIR}/tools/av_sync/caption_overlay.cc")
  target_include_directories(av_sync_capture_runner PRIVATE
    "${PROJECT_SOURCE_DIR}/tools/av_sync")
  target_link_libraries(av_sync_capture_runner PRIVATE
    lux::player lux::desktop_ui penumbra::desktop_port umbra::pipeline
    umbra::observability umbra::text absl::strings)
  lux_target_options(av_sync_capture_runner)
  lux_add_test(NAME av_sync_capture_runner_cli
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/av_sync/capture_runner_cli_test.py"
      "$<TARGET_FILE:av_sync_capture_runner>"
    LABELS unit)
  lux_add_test(NAME av_sync_capture_integration
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/av_sync/capture_integration.py"
      "$<TARGET_FILE:av_sync_capture_runner>"
      "${PROJECT_SOURCE_DIR}/tools/av_sync/av_sync.py"
    LABELS integration
    PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  lux_add_test(NAME av_sync_capture_integration_ts
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/av_sync/capture_integration.py"
      --container ts
      "$<TARGET_FILE:av_sync_capture_runner>"
      "${PROJECT_SOURCE_DIR}/tools/av_sync/av_sync.py"
    LABELS integration
    PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  lux_add_test(NAME av_sync_capture_integration_captions
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/av_sync/capture_integration.py"
      --captions
      "$<TARGET_FILE:av_sync_capture_runner>"
      "${PROJECT_SOURCE_DIR}/tools/av_sync/av_sync.py"
    LABELS integration
    PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  foreach(av_sync_rate 0.5 1.5 2.0)
    lux_add_test(NAME av_sync_capture_integration_rate_${av_sync_rate}
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/av_sync/capture_integration.py"
        "$<TARGET_FILE:av_sync_capture_runner>"
        "${PROJECT_SOURCE_DIR}/tools/av_sync/av_sync.py"
        ${av_sync_rate}
      LABELS integration
      PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  endforeach()
endif()
add_subdirectory(penumbra_protocol)
add_subdirectory(penumbra_reference_player)
add_subdirectory(penumbra_android)
add_subdirectory(penumbra_web)
if(TARGET penumbra::android_capability)
  add_subdirectory(penumbra_android_capability)
endif()
if(TARGET penumbra::android_captions)
  add_subdirectory(penumbra_android_captions)
endif()

add_subdirectory(umbra/base)
add_subdirectory(umbra/text)
add_subdirectory(umbra/settings)
add_subdirectory(umbra/theme)
if(LUX_BUILD_UI)
  add_subdirectory(umbra/ui)
  add_subdirectory(umbra/player_ui)
endif()
add_subdirectory(umbra/pipeline)
add_subdirectory(umbra/source)
add_subdirectory(umbra/codec)
add_subdirectory(umbra/demux)
add_subdirectory(umbra/manifest)
add_subdirectory(umbra/ads)
if(LUX_BUILD_UI)
  add_subdirectory(umbra/ads_ui)
endif()
add_subdirectory(umbra/fetch)
add_subdirectory(umbra/observability)
add_subdirectory(umbra/abr)
add_subdirectory(umbra/player)
add_subdirectory(umbra/ads_player)
add_subdirectory(umbra/drm)
add_subdirectory(c_api)
add_subdirectory(api_conformance)
add_subdirectory(conformance_driver)

add_subdirectory(antumbra/design_tokens)
if(LUX_BUILD_UI AND LUX_PORT STREQUAL "desktop")
  add_subdirectory(antumbra/desktop_ui)
endif()
if(LUX_PORT STREQUAL "desktop")
  add_subdirectory(antumbra/apps)
endif()
add_subdirectory(fuzz)
if(LUX_SANITIZER_CANARIES)
  add_executable(lux_sanitizer_canaries sanitizers/canary.cc)
  target_link_libraries(lux_sanitizer_canaries PRIVATE Threads::Threads)
  lux_target_options(lux_sanitizer_canaries)

  if(LUX_SANITIZER STREQUAL "address")
    set(_sanitizer_canaries
      "heap-buffer-overflow|ERROR: AddressSanitizer: heap-buffer-overflow"
      "signed-overflow|runtime error: signed integer overflow")
  else()
    set(_sanitizer_canaries "data-race|WARNING: ThreadSanitizer: data race")
  endif()
  set(_sanitizer_canary_tests "")
  foreach(_canary IN LISTS _sanitizer_canaries)
    string(REPLACE "|" ";" _canary_fields "${_canary}")
    list(GET _canary_fields 0 _canary_name)
    list(GET _canary_fields 1 _canary_diagnostic)
    list(APPEND _sanitizer_canary_tests
      sanitizer_canary_${_canary_name})
    add_test(NAME sanitizer_canary_${_canary_name}
      COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tools/ci/run_sanitizer_canary.py"
        --executable "$<TARGET_FILE:lux_sanitizer_canaries>"
        --case "${_canary_name}"
        --diagnostic "${_canary_diagnostic}")
  endforeach()
  set_tests_properties(${_sanitizer_canary_tests}
    PROPERTIES LABELS sanitizer_canary)
endif()
if(Python3_VERSION VERSION_GREATER_EQUAL 3.11)
  add_test(NAME error_catalogue_drift
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/errors/generate.py"
      --check)
  add_test(NAME decoder_blocklist_drift
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/decoders/generate_blocklist.py" --check)
  add_test(NAME decoder_blocklist_generator
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/decoders/generate_blocklist_test.py")
  add_test(NAME settings_codegen_drift
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/settings/generate.py" --check)
  add_test(NAME settings_codegen_generator
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover
      -s "${PROJECT_SOURCE_DIR}/tools/settings" -p "test_generate.py")
  add_test(NAME abi_codegen_generator
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover
      -s "${PROJECT_SOURCE_DIR}/tools/settings" -p "test_abi.py")
  add_test(NAME apple_framework_headers
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover
      -s "${PROJECT_SOURCE_DIR}/tools/apple" -p "test_build_xcframework.py")
  add_test(NAME error_catalogue_generator
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/errors/generate_test.py")
  add_test(NAME api_conformance_table_drift
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/api_conformance/generate.py" --check)
  add_test(NAME api_conformance_table_generator
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/api_conformance/generate_test.py")
  add_test(NAME url_player_emulation_table_drift
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/url_player_emulation/generate.py" --check)
  add_test(NAME url_player_emulation_table_generator
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/url_player_emulation/generate_test.py")
  add_test(NAME api_conformance_wpt_index
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/api_conformance/check_wpt_index.py")
  add_test(NAME api_conformance_wpt_index_checker
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/api_conformance/check_wpt_index_test.py")
  set_tests_properties(api_conformance_wpt_index api_conformance_wpt_index_checker
    PROPERTIES LABELS api_conformance)
  add_subdirectory(conformance)
elseif(LUX_CONFORMANCE_ASSETS)
  message(FATAL_ERROR "LUX_CONFORMANCE_ASSETS requires Python 3.11 or newer.")
endif()
add_test(NAME status_nodiscard
  COMMAND "${CMAKE_COMMAND}"
    "-DLUX_SOURCE=${PROJECT_SOURCE_DIR}"
    "-DLUX_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/status-nodiscard"
    "-DLUX_GENERATOR=${CMAKE_GENERATOR}"
    "-DLUX_CONSUMER_CACHE=${_consumer_cache_file}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/build/status_nodiscard/run.cmake")
add_test(NAME settings_typed_get_rejects_wrong_type
  COMMAND "${CMAKE_COMMAND}"
    "-DLUX_SOURCE=${PROJECT_SOURCE_DIR}"
    "-DLUX_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/settings-typed-get"
    "-DLUX_GENERATOR=${CMAKE_GENERATOR}"
    "-DLUX_CONSUMER_CACHE=${_consumer_cache_file}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/build/settings_typed_get/run.cmake")
set(_fake_clock_lint "${PROJECT_SOURCE_DIR}/tools/testing/check_fake_clock_sleeps.py")
add_test(NAME fake_clock_sleep_lint.unit
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/testing/check_fake_clock_sleeps_test.py")
add_test(NAME fake_clock_sleep_lint
  COMMAND "${Python3_EXECUTABLE}" "${_fake_clock_lint}"
    "${PROJECT_SOURCE_DIR}/test" "${PROJECT_SOURCE_DIR}/umbra"
    --exclude "${CMAKE_CURRENT_SOURCE_DIR}/build")
add_test(NAME fake_clock_sleep_lint.rejects_real_sleep
  COMMAND "${Python3_EXECUTABLE}" "${_fake_clock_lint}"
    "${CMAKE_CURRENT_SOURCE_DIR}/build/fake_clock_sleeps")
set_tests_properties(fake_clock_sleep_lint.rejects_real_sleep PROPERTIES
  PASS_REGULAR_EXPRESSION
    "sleeping_test\\.cc:8: real sleep in a test that uses the fake clock")
lux_add_test(NAME check_test_labels.unit
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/testing/check_test_labels_test.py"
  LABELS unit)
