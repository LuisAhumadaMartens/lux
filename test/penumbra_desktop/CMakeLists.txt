add_executable(penumbra_desktop_video_test video_conversion_test.cc)
target_link_libraries(penumbra_desktop_video_test PRIVATE
  penumbra::desktop GTest::gtest_main)
lux_target_options(penumbra_desktop_video_test)
gtest_discover_tests(penumbra_desktop_video_test
  TEST_PREFIX "penumbra_desktop_video_test.")

add_executable(colour_conversion_benchmark colour_conversion_benchmark.cc)
target_link_libraries(colour_conversion_benchmark PRIVATE
  penumbra::desktop benchmark::benchmark_main)
lux_target_options(colour_conversion_benchmark)
add_test(NAME colour_conversion_benchmark
  COMMAND colour_conversion_benchmark --benchmark_min_time=0.01s)
set_tests_properties(colour_conversion_benchmark PROPERTIES LABELS benchmark)

add_executable(penumbra_desktop_tone_mapping_test tone_mapping_test.cc)
target_link_libraries(penumbra_desktop_tone_mapping_test PRIVATE
  penumbra::desktop GTest::gtest_main)
lux_target_options(penumbra_desktop_tone_mapping_test)
gtest_discover_tests(penumbra_desktop_tone_mapping_test
  TEST_PREFIX "penumbra_desktop_tone_mapping_test.")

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

add_executable(penumbra_desktop_clear_key_test
  clear_key_decryption_test.cc
  "${PROJECT_SOURCE_DIR}/test/umbra/demux/mp4_builder.cc"
  "${PROJECT_SOURCE_DIR}/test/umbra/demux/test_support.cc")
target_include_directories(penumbra_desktop_clear_key_test PRIVATE
  "${PROJECT_SOURCE_DIR}/test/umbra/demux")
target_compile_definitions(penumbra_desktop_clear_key_test PRIVATE
  "LUX_DEMUX_FIXTURE_DIR=\"${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures\"")
target_link_libraries(penumbra_desktop_clear_key_test PRIVATE
  penumbra::desktop_crypto umbra::drm_license umbra::demux GTest::gtest_main)
lux_target_options(penumbra_desktop_clear_key_test)
gtest_discover_tests(penumbra_desktop_clear_key_test
  TEST_PREFIX "penumbra_desktop_clear_key_test.")

add_executable(clear_key_decryption_benchmark
  clear_key_decryption_benchmark.cc)
target_link_libraries(clear_key_decryption_benchmark PRIVATE
  penumbra::desktop_crypto umbra::drm_license benchmark::benchmark_main)
lux_target_options(clear_key_decryption_benchmark)
add_test(NAME clear_key_decryption_benchmark
  COMMAND clear_key_decryption_benchmark --benchmark_min_time=0.01s)
set_tests_properties(clear_key_decryption_benchmark PROPERTIES
  LABELS benchmark)

if(TARGET penumbra_desktop_decode_testing)
  add_executable(penumbra_desktop_reconfiguration_test
    decoder_reconfiguration_test.cc)
  target_link_libraries(penumbra_desktop_reconfiguration_test PRIVATE
    penumbra_desktop_decode_testing penumbra::desktop_capability
    penumbra::reference_player GTest::gtest_main)
  if(APPLE)
    target_link_libraries(penumbra_desktop_reconfiguration_test PRIVATE
      penumbra::desktop_port
      "-framework CoreFoundation" "-framework CoreVideo"
      "-framework CoreMedia" "-framework VideoToolbox")
  endif()
  lux_target_options(penumbra_desktop_reconfiguration_test)
  gtest_discover_tests(penumbra_desktop_reconfiguration_test
    TEST_PREFIX "penumbra_desktop_reconfiguration_test.")
endif()

find_package(OpenSSL REQUIRED)
add_executable(penumbra_desktop_port_test
  audio_preferences_test.cc
  caption_preferences_test.cc
  desktop_port_test.cc
  display_policy_test.cc
  http_test_server.cc)
target_include_directories(penumbra_desktop_port_test PRIVATE
  "${PROJECT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/penumbra/reference_player/internal_include")
target_link_libraries(penumbra_desktop_port_test PRIVATE
  penumbra::desktop_port penumbra::reference_player OpenSSL::SSL OpenSSL::Crypto Threads::Threads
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
  audio_sink_test.cc
  paced_audio_sink_test.cc)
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

add_executable(penumbra_desktop_ambient_fill_test
  ambient_fill_test.cc ambient_filter_test.cc)
target_link_libraries(penumbra_desktop_ambient_fill_test PRIVATE
  penumbra::desktop umbra::base GTest::gtest_main)
target_compile_definitions(penumbra_desktop_ambient_fill_test PRIVATE
  LUX_AMBIENT_VECTORS="${PROJECT_SOURCE_DIR}/test/fixtures/ambient_fill_vectors.json")
lux_target_options(penumbra_desktop_ambient_fill_test)
gtest_discover_tests(penumbra_desktop_ambient_fill_test
  TEST_PREFIX "penumbra_desktop_ambient_fill_test.")

include("${PROJECT_SOURCE_DIR}/cmake/LuxShaderBlobs.cmake")
set(_sample_effect_source "${CMAKE_CURRENT_BINARY_DIR}/sample_effect_blobs.cc")
lux_generate_shader_blobs("${_sample_effect_source}"
  "${PROJECT_SOURCE_DIR}/penumbra/desktop/video/shaders/generated"
  sample_effect.frag:SampleEffectFragmentShader)

add_executable(penumbra_desktop_golden_test
  ambient_effect_golden_test.cc
  ambient_filter_golden_test.cc
  ambient_golden_test.cc
  glass_golden_test.cc
  gpu_presenter_conformance_test.cc
  offscreen_presenter.cc
  presenter_conformance.cc
  video_golden_test.cc
  "${_sample_effect_source}")
if(APPLE)
  target_sources(penumbra_desktop_golden_test PRIVATE
    metal_core_video_test.cc
    metal_presenter_conformance_test.cc
    metal_presenter_test.cc
    metal_window_test.cc)
endif()
target_link_libraries(penumbra_desktop_golden_test PRIVATE
  penumbra::desktop penumbra::desktop_port umbra::base GTest::gtest_main)
target_compile_definitions(penumbra_desktop_golden_test PRIVATE
  LUX_FILTER_PARITY="${PROJECT_SOURCE_DIR}/test/fixtures/video_filter_parity.json"
  LUX_FILTER_VECTORS="${PROJECT_SOURCE_DIR}/test/fixtures/video_filter_vectors.json")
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

add_executable(penumbra_desktop_udp_test
  udp_byte_stream_provider_test.cc)
target_link_libraries(penumbra_desktop_udp_test PRIVATE
  penumbra::desktop_udp umbra::source GTest::gtest_main)
lux_target_options(penumbra_desktop_udp_test)
gtest_discover_tests(penumbra_desktop_udp_test
  TEST_PREFIX "penumbra_desktop_udp_test."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)

add_executable(penumbra_desktop_srt_test
  srt_byte_stream_provider_test.cc)
target_link_libraries(penumbra_desktop_srt_test PRIVATE
  penumbra::desktop_srt PkgConfig::SRT GTest::gtest_main)
lux_target_options(penumbra_desktop_srt_test)
gtest_discover_tests(penumbra_desktop_srt_test
  TEST_PREFIX "penumbra_desktop_srt_test."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)

find_package(OpenSSL 3.5 REQUIRED)
add_executable(penumbra_desktop_rtmp_test
  rtmp_byte_stream_provider_test.cc)
target_include_directories(penumbra_desktop_rtmp_test PRIVATE
  "${PROJECT_SOURCE_DIR}/test/penumbra_protocol")
target_link_libraries(penumbra_desktop_rtmp_test PRIVATE
  penumbra::desktop_rtmp umbra::source OpenSSL::SSL OpenSSL::Crypto
  Threads::Threads GTest::gtest_main)
lux_target_options(penumbra_desktop_rtmp_test)
gtest_discover_tests(penumbra_desktop_rtmp_test
  TEST_PREFIX "penumbra_desktop_rtmp_test."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 300)

add_executable(penumbra_desktop_rtsp_digest_test
  rtsp_digest_auth_test.cc)
target_link_libraries(penumbra_desktop_rtsp_digest_test PRIVATE
  penumbra::desktop_crypto penumbra::protocol GTest::gtest_main)
lux_target_options(penumbra_desktop_rtsp_digest_test)
gtest_discover_tests(penumbra_desktop_rtsp_digest_test
  TEST_PREFIX "penumbra_desktop_rtsp_digest_test.")

add_executable(penumbra_desktop_rtsp_test
  rtsp_elementary_stream_provider_test.cc)
target_link_libraries(penumbra_desktop_rtsp_test PRIVATE
  penumbra::desktop_rtsp Threads::Threads GTest::gtest_main)
lux_target_options(penumbra_desktop_rtsp_test)
gtest_discover_tests(penumbra_desktop_rtsp_test
  TEST_PREFIX "penumbra_desktop_rtsp_test."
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

add_executable(penumbra_desktop_license_test
  license_exchange_http_test.cc
  http_test_server.cc)
target_link_libraries(penumbra_desktop_license_test PRIVATE
  penumbra::desktop_http umbra::drm_license OpenSSL::SSL OpenSSL::Crypto
  Threads::Threads GTest::gtest_main)
lux_target_options(penumbra_desktop_license_test)
gtest_discover_tests(penumbra_desktop_license_test
  TEST_PREFIX "penumbra_desktop_license_test."
  DISCOVERY_TIMEOUT 60
  PROPERTIES TIMEOUT 120)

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

  add_executable(ambient_gpu_benchmark ambient_gpu_benchmark.cc)
  target_link_libraries(ambient_gpu_benchmark PRIVATE
    penumbra::desktop penumbra::desktop_port benchmark::benchmark_main GTest::gtest
    "-framework CoreFoundation" "-framework CoreVideo")
  lux_target_options(ambient_gpu_benchmark)

  add_executable(playback_gpu_benchmark playback_gpu_benchmark.cc)
  target_link_libraries(playback_gpu_benchmark PRIVATE
    penumbra::desktop penumbra::desktop_port benchmark::benchmark_main GTest::gtest
    "-framework CoreFoundation" "-framework CoreVideo")
  lux_target_options(playback_gpu_benchmark)

  add_library(penumbra_desktop_videotoolbox_session_observer SHARED
    videotoolbox_session_observer.cc)
  target_link_libraries(penumbra_desktop_videotoolbox_session_observer PRIVATE
    "-framework CoreFoundation" "-framework CoreMedia" "-framework VideoToolbox")
  lux_target_options(penumbra_desktop_videotoolbox_session_observer)

  add_executable(penumbra_desktop_videotoolbox_test
    videotoolbox_decoder_test.cc
    videotoolbox_window_test.cc
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/mp4_builder.cc"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux/test_support.cc")
  target_include_directories(penumbra_desktop_videotoolbox_test PRIVATE
    "${PROJECT_SOURCE_DIR}"
    "${PROJECT_SOURCE_DIR}/test/umbra/demux")
  target_compile_definitions(penumbra_desktop_videotoolbox_test PRIVATE
    "LUX_FFMPEG_PATENT_DECODERS=$<BOOL:${LUX_FFMPEG_PATENT_DECODERS}>"
    "LUX_DEMUX_FIXTURE_DIR=\"${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures\"")
  target_link_libraries(penumbra_desktop_videotoolbox_test PRIVATE
    penumbra::desktop penumbra::desktop_port penumbra::desktop_capability
    penumbra_desktop_decode_testing umbra::demux GTest::gmock GTest::gtest_main
    penumbra_desktop_videotoolbox_session_observer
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
