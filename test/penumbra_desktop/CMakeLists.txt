add_executable(penumbra_desktop_video_test video_conversion_test.cc)
target_link_libraries(penumbra_desktop_video_test PRIVATE
  penumbra::desktop GTest::gtest_main)
lux_target_options(penumbra_desktop_video_test)
gtest_discover_tests(penumbra_desktop_video_test
  TEST_PREFIX "penumbra_desktop_video_test.")

add_executable(penumbra_desktop_video_sink_test video_sink_test.cc)
target_link_libraries(penumbra_desktop_video_sink_test PRIVATE
  penumbra::desktop penumbra::desktop_port GTest::gtest_main)
lux_target_options(penumbra_desktop_video_sink_test)
gtest_discover_tests(penumbra_desktop_video_sink_test
  TEST_PREFIX "penumbra_desktop_video_sink_test.")

add_executable(penumbra_desktop_headless_sink_test headless_video_sink_test.cc)
target_link_libraries(penumbra_desktop_headless_sink_test PRIVATE
  penumbra::desktop absl::status absl::time GTest::gtest_main)
lux_target_options(penumbra_desktop_headless_sink_test)
gtest_discover_tests(penumbra_desktop_headless_sink_test
  TEST_PREFIX "penumbra_desktop_headless_sink_test.")

add_executable(penumbra_desktop_presenter_test
  presenter_conformance.cc
  presenter_contract_test.cc
  refresh_sequencer_test.cc)
target_link_libraries(penumbra_desktop_presenter_test PRIVATE
  penumbra::desktop absl::status absl::statusor Threads::Threads
  GTest::gtest_main)
lux_target_options(penumbra_desktop_presenter_test)
gtest_discover_tests(penumbra_desktop_presenter_test
  TEST_PREFIX "penumbra_desktop_presenter_test.")

find_package(OpenSSL REQUIRED)
add_executable(penumbra_desktop_port_test
  audio_preferences_test.cc
  caption_preferences_test.cc
  desktop_port_test.cc
  http_test_server.cc)
target_include_directories(penumbra_desktop_port_test PRIVATE
  "${PROJECT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/penumbra/reference_player/internal_include")
target_link_libraries(penumbra_desktop_port_test PRIVATE
  penumbra::desktop_port OpenSSL::SSL OpenSSL::Crypto Threads::Threads
  GTest::gtest_main)
if(APPLE)
  target_link_libraries(penumbra_desktop_port_test PRIVATE
    "-framework CoreFoundation" "-framework CoreMedia" "-framework VideoToolbox")
endif()
lux_target_options(penumbra_desktop_port_test)
gtest_discover_tests(penumbra_desktop_port_test
  TEST_PREFIX "penumbra_desktop_port_test.")

add_executable(penumbra_desktop_conformance_test
  desktop_conformance_test.cc
  http_test_server.cc)
target_include_directories(penumbra_desktop_conformance_test PRIVATE
  "${PROJECT_SOURCE_DIR}/test/penumbra_conformance/include")
target_compile_definitions(penumbra_desktop_conformance_test PRIVATE
  "LUX_FALLBACK_FIXTURE_DIR=\"${PROJECT_SOURCE_DIR}/test/fixtures/fallback_demux\"")
target_link_libraries(penumbra_desktop_conformance_test PRIVATE
  penumbra::desktop_port penumbra_desktop_decode_testing penumbra::conformance_kit
  penumbra::conformance_main umbra::base_test_support absl::strings
  OpenSSL::SSL OpenSSL::Crypto Threads::Threads GTest::gtest)
lux_target_options(penumbra_desktop_conformance_test)
gtest_discover_tests(penumbra_desktop_conformance_test
  TEST_PREFIX "penumbra_desktop_conformance."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)
add_test(NAME penumbra_desktop_conformance_report
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/test/penumbra_conformance/check_report.py"
    --executable "$<TARGET_FILE:penumbra_desktop_conformance_test>"
    --output "${CMAKE_CURRENT_BINARY_DIR}/desktop_port_conformance_report.json"
    --port desktop)
set_tests_properties(penumbra_desktop_conformance_report PROPERTIES TIMEOUT 300)

add_executable(penumbra_desktop_audio_test
  audio_renderer_test.cc
  audio_sink_test.cc)
target_include_directories(penumbra_desktop_audio_test PRIVATE
  "${PROJECT_SOURCE_DIR}/penumbra/reference_player/internal_include")
target_link_libraries(penumbra_desktop_audio_test PRIVATE
  penumbra::desktop penumbra::desktop_port penumbra::reference_player
  GTest::gtest_main)
lux_target_options(penumbra_desktop_audio_test)
gtest_discover_tests(penumbra_desktop_audio_test
  TEST_PREFIX "penumbra_desktop_audio_test.")

if(LUX_SANITIZER STREQUAL "none")
  add_executable(penumbra_desktop_audio_allocation_test
    audio_allocation_test.cc)
  target_include_directories(penumbra_desktop_audio_allocation_test PRIVATE
    "${PROJECT_SOURCE_DIR}/penumbra/reference_player/internal_include")
  target_link_libraries(penumbra_desktop_audio_allocation_test PRIVATE
    penumbra::desktop penumbra::desktop_port penumbra::reference_player
    GTest::gtest_main)
  lux_target_options(penumbra_desktop_audio_allocation_test)
  gtest_discover_tests(penumbra_desktop_audio_allocation_test
    TEST_PREFIX "penumbra_desktop_audio_allocation_test.")
endif()

add_executable(penumbra_desktop_golden_test
  gpu_presenter_conformance_test.cc
  offscreen_presenter.cc
  presenter_conformance.cc
  video_golden_test.cc)
if(APPLE)
  target_sources(penumbra_desktop_golden_test PRIVATE
    metal_core_video_test.cc
    metal_presenter_conformance_test.cc
    metal_presenter_test.cc
    metal_window_test.cc)
endif()
target_link_libraries(penumbra_desktop_golden_test PRIVATE
  penumbra::desktop penumbra::desktop_port GTest::gtest_main)
if(APPLE)
  target_link_libraries(penumbra_desktop_golden_test PRIVATE
    "-framework CoreFoundation" "-framework CoreVideo")
endif()
lux_target_options(penumbra_desktop_golden_test)
add_executable(penumbra_desktop_file_test file_byte_stream_provider_test.cc)
target_link_libraries(penumbra_desktop_file_test PRIVATE
  penumbra::desktop_file umbra::source GTest::gtest_main)
target_compile_definitions(penumbra_desktop_file_test PRIVATE
  LUX_FILE_TEST_DIRECTORY="${CMAKE_CURRENT_BINARY_DIR}/file_provider")
lux_target_options(penumbra_desktop_file_test)
gtest_discover_tests(penumbra_desktop_file_test
  TEST_PREFIX "penumbra_desktop_file_test."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)

find_package(CURL CONFIG REQUIRED)
find_package(OpenSSL 3.5 REQUIRED)
add_executable(penumbra_desktop_http_test
  curl_http_transport_test.cc
  http_test_server.cc)
target_link_libraries(penumbra_desktop_http_test PRIVATE
  penumbra::desktop_http umbra::source CURL::libcurl
  OpenSSL::SSL OpenSSL::Crypto Threads::Threads GTest::gtest_main)
lux_target_options(penumbra_desktop_http_test)
gtest_discover_tests(penumbra_desktop_http_test
  TEST_PREFIX "penumbra_desktop_http_test."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)

set(_golden_properties LABELS golden)
if(LUX_SANITIZER STREQUAL "thread")
  list(APPEND _golden_properties ENVIRONMENT_MODIFICATION
    "TSAN_OPTIONS=string_append::suppressions=${PROJECT_SOURCE_DIR}/test/sanitizers/tsan.supp")
elseif(LUX_SANITIZER STREQUAL "address" AND
    CMAKE_SYSTEM_NAME STREQUAL "Linux" AND DEFINED ENV{LUX_LAVAPIPE_LIBRARY})
  list(APPEND _golden_properties ENVIRONMENT_MODIFICATION
    "LD_PRELOAD=path_list_prepend:$ENV{LUX_LAVAPIPE_LIBRARY}")
endif()
gtest_discover_tests(penumbra_desktop_golden_test
  TEST_PREFIX "penumbra_desktop_golden_test."
  TEST_FILTER "-*Window*"
  PROPERTIES ${_golden_properties})
gtest_discover_tests(penumbra_desktop_golden_test
  TEST_PREFIX "penumbra_desktop_golden_test."
  TEST_FILTER "*Window*"
  PROPERTIES ${_golden_properties} RESOURCE_LOCK lux_display_link_window)

if(APPLE)
  add_executable(penumbra_desktop_core_video_test core_video_surface_test.cc)
  target_link_libraries(penumbra_desktop_core_video_test PRIVATE
    penumbra::desktop penumbra::desktop_port GTest::gtest_main
    "-framework CoreFoundation" "-framework CoreVideo")
  lux_target_options(penumbra_desktop_core_video_test)
  gtest_discover_tests(penumbra_desktop_core_video_test
    TEST_PREFIX "penumbra_desktop_core_video_test."
    PROPERTIES ${_golden_properties})
  add_executable(metal_import_benchmark metal_import_benchmark.cc)
  target_link_libraries(metal_import_benchmark PRIVATE
    penumbra::desktop penumbra::desktop_port benchmark::benchmark GTest::gtest
    "-framework CoreFoundation" "-framework CoreVideo")
  lux_target_options(metal_import_benchmark)

  add_executable(penumbra_desktop_videotoolbox_test
    videotoolbox_decoder_test.cc
    videotoolbox_window_test.cc
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/mp4_builder.cc"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/test_support.cc")
  target_include_directories(penumbra_desktop_videotoolbox_test PRIVATE
    "${PROJECT_SOURCE_DIR}"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux")
  target_compile_definitions(penumbra_desktop_videotoolbox_test PRIVATE
    "LUX_DEMUX_FIXTURE_DIR=\"${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures\"")
  target_link_libraries(penumbra_desktop_videotoolbox_test PRIVATE
    penumbra::desktop penumbra::desktop_port penumbra::desktop_capability
    penumbra_desktop_decode_testing umbra::demux GTest::gmock GTest::gtest_main
    "-framework CoreFoundation" "-framework CoreVideo" "-framework CoreMedia"
    "-framework VideoToolbox")
  lux_target_options(penumbra_desktop_videotoolbox_test)
  gtest_discover_tests(penumbra_desktop_videotoolbox_test
    TEST_PREFIX "penumbra_desktop_videotoolbox_test."
    TEST_FILTER "-*Window*"
    PROPERTIES ${_golden_properties})
  gtest_discover_tests(penumbra_desktop_videotoolbox_test
    TEST_PREFIX "penumbra_desktop_videotoolbox_test."
    TEST_FILTER "*Window*"
    PROPERTIES ${_golden_properties} RESOURCE_LOCK lux_display_link_window)
endif()

set(_shader_host_root "${VCPKG_INSTALLED_DIR}/x64-linux")
find_program(LUX_SHADERCROSS shadercross
  PATHS "${_shader_host_root}/tools/sdl3-shadercross"
  NO_DEFAULT_PATH)
if(LUX_SHADERCROSS)
  add_test(NAME shader_outputs_match_sources
    COMMAND "${Python3_EXECUTABLE}"
      "${PROJECT_SOURCE_DIR}/tools/shaders/generate.py" --check
      --shadercross "${LUX_SHADERCROSS}"
      --output-dir "${CMAKE_CURRENT_BINARY_DIR}/shaders-regenerated"
      --library-path "${_shader_host_root}/lib")
endif()
add_test(NAME shader_generator.unit
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/shaders/generate_test.py")
