find_package(ZLIB REQUIRED)
find_package(Freetype REQUIRED)

add_executable(desktop_ui_unit_test accessibility_publisher_test.cc
  accessibility_tree_test.cc accessibility_update_test.cc font_memory_test.cc
  interface_fonts_test.cc playback_pressure_test.cc system_fallback_test.cc
  theme_animation_vectors_test.cc theme_animator_test.cc theme_audit_test.cc
  unit_test.cc video_effects_test.cc window_sizing_test.cc)
target_compile_definitions(desktop_ui_unit_test PRIVATE
  LUX_UI_CAPTION_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/captions"
  LUX_UI_LAYOUT_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tools/design/fixtures"
  LUX_UI_THEME_DIR="${PROJECT_SOURCE_DIR}/themes"
  LUX_UI_ANIMATION_VECTORS="${PROJECT_SOURCE_DIR}/test/fixtures/theme_animation_vectors.json"
  LUX_UI_FONT_COLLECTION="${PROJECT_SOURCE_DIR}/test/fuzz/caption_font_fuzzer/corpus/mixed_collection")
target_include_directories(desktop_ui_unit_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/umbra/player/internal_include"
  "${PROJECT_SOURCE_DIR}/test/umbra/theme"
  "${PROJECT_SOURCE_DIR}/test/umbra/ui")
target_link_libraries(desktop_ui_unit_test PRIVATE
  lux::desktop_ui umbra::caption_preferences umbra::settings
  umbra::observability umbra::text umbra::theme umbra::ui_test_support
  penumbra::desktop_fonts Freetype::Freetype GTest::gtest_main)
if(APPLE)
  target_sources(desktop_ui_unit_test PRIVATE accessibility_bridge_mac_test.mm)
  set_source_files_properties(accessibility_bridge_mac_test.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(desktop_ui_unit_test PRIVATE "-framework AppKit")
endif()
lux_target_options(desktop_ui_unit_test)
gtest_discover_tests(desktop_ui_unit_test
  TEST_PREFIX "desktop_ui_unit_test."
  DISCOVERY_TIMEOUT 60)

add_executable(icon_atlas_benchmark icon_atlas_benchmark.cc)
target_compile_definitions(icon_atlas_benchmark PRIVATE
  LUX_OFFICIAL_THEMES="${PROJECT_SOURCE_DIR}/themes")
target_link_libraries(icon_atlas_benchmark PRIVATE
  lux::desktop_ui umbra::theme absl::strings benchmark::benchmark_main)
lux_target_options(icon_atlas_benchmark)
add_test(NAME icon_atlas_benchmark
  COMMAND icon_atlas_benchmark --benchmark_min_time=0.01s)
set_tests_properties(icon_atlas_benchmark PROPERTIES LABELS benchmark)

add_executable(theme_animation_benchmark theme_animation_benchmark.cc)
target_compile_definitions(theme_animation_benchmark PRIVATE
  LUX_UI_THEME_DIR="${PROJECT_SOURCE_DIR}/themes")
target_include_directories(theme_animation_benchmark PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(theme_animation_benchmark PRIVATE
  lux::desktop_ui umbra::theme benchmark::benchmark_main)
lux_target_options(theme_animation_benchmark)
add_test(NAME theme_animation_benchmark
  COMMAND theme_animation_benchmark --benchmark_min_time=0.01s)
set_tests_properties(theme_animation_benchmark PROPERTIES LABELS benchmark)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/actual")
add_executable(desktop_ui_golden_test
  attachment_font_test.cc gpu_test.cc caption_golden_test.cc dash_stpp_window_test.cc
  presenter_window_test.cc theme_animation_slots_test.cc theme_animation_test.cc
  window_test.cc
  "${PROJECT_SOURCE_DIR}/test/penumbra_desktop/offscreen_presenter.cc")
target_include_directories(desktop_ui_golden_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/test/umbra/ui"
  "${PROJECT_SOURCE_DIR}/test/penumbra_desktop")
target_compile_definitions(desktop_ui_golden_test PRIVATE
  LUX_UI_THEME_DIR="${PROJECT_SOURCE_DIR}/themes"
  LUX_UI_ANIMATION_VECTORS="${PROJECT_SOURCE_DIR}/test/fixtures/theme_animation_vectors.json"
  LUX_UI_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
  LUX_UI_LAYOUT_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tools/design/fixtures"
  LUX_UI_CAPTION_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/captions"
  LUX_UI_FONT_COLLECTION="${PROJECT_SOURCE_DIR}/test/fuzz/caption_font_fuzzer/corpus/mixed_collection"
  LUX_UI_ACTUAL_DIR="${CMAKE_CURRENT_BINARY_DIR}/actual"
  LUX_UI_ANIMATION_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/test/fixtures/theme_animation")
target_link_libraries(desktop_ui_golden_test PRIVATE
  lux::desktop_ui umbra::caption_preferences umbra::observability
  umbra::pipeline umbra::settings umbra::text
  umbra::theme umbra::ui_test_support lux_test::fake_port lux_test::player_fixture
  umbra_caption_conformance_fixture GTest::gtest_main ZLIB::ZLIB)
if(APPLE)
  target_link_libraries(desktop_ui_golden_test PRIVATE
    "-framework CoreFoundation" "-framework MediaAccessibility")
endif()
lux_target_options(desktop_ui_golden_test)
set(_gpu_environment)
if(LUX_SANITIZER STREQUAL "thread")
  list(APPEND _gpu_environment ENVIRONMENT_MODIFICATION
    "TSAN_OPTIONS=string_append::suppressions=${PROJECT_SOURCE_DIR}/test/sanitizers/tsan.supp")
elseif(LUX_SANITIZER STREQUAL "address" AND
    CMAKE_SYSTEM_NAME STREQUAL "Linux" AND DEFINED ENV{LUX_LAVAPIPE_LIBRARY})
  list(APPEND _gpu_environment ENVIRONMENT_MODIFICATION
    "LD_PRELOAD=path_list_prepend:$ENV{LUX_LAVAPIPE_LIBRARY}")
endif()
gtest_discover_tests(desktop_ui_golden_test
  TEST_PREFIX "desktop_ui_golden_test."
  TEST_FILTER "-*Window*"
  DISCOVERY_TIMEOUT 60
  PROPERTIES LABELS golden ${_gpu_environment})
gtest_discover_tests(desktop_ui_golden_test
  TEST_PREFIX "desktop_ui_golden_test."
  TEST_FILTER "*Window*-DashStppWindowConformance.*:VastWindowConformance.*"
  DISCOVERY_TIMEOUT 60
  PROPERTIES LABELS golden ${_gpu_environment} RESOURCE_LOCK lux_display_link_window)

if(LUX_BUILD_ADS)
  target_sources(desktop_ui_golden_test PRIVATE vast_window_test.cc)
  lux_add_test(NAME conformance.desktop_vast_playback
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/test/conformance/vast_window_playback.py"
      "$<TARGET_FILE:desktop_ui_golden_test>" "${PROJECT_SOURCE_DIR}/test/umbra/demux/fixtures"
      "${PROJECT_SOURCE_DIR}/test/fixtures/web/mse_conformance"
    LABELS conformance
    PROPERTIES ${_gpu_environment} SKIP_RETURN_CODE 77 TIMEOUT 600 RESOURCE_LOCK lux_display_link_window)
endif()

add_test(NAME desktop_ui_literal_lint
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/ui/check_literals.py")
add_test(NAME desktop_ui_literal_lint.unit
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/ui/test_check_literals.py")
