find_package(ZLIB REQUIRED)
find_package(Freetype REQUIRED)

add_executable(desktop_ui_unit_test font_memory_test.cc unit_test.cc)
target_include_directories(desktop_ui_unit_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/umbra/player/internal_include"
  "${PROJECT_SOURCE_DIR}/test/umbra/ui")
target_link_libraries(desktop_ui_unit_test PRIVATE
  lux::desktop_ui umbra::caption_preferences umbra::settings
  umbra::observability umbra::ui_test_support
  Freetype::Freetype GTest::gtest_main)
lux_target_options(desktop_ui_unit_test)
gtest_discover_tests(desktop_ui_unit_test
  TEST_PREFIX "desktop_ui_unit_test."
  DISCOVERY_TIMEOUT 60)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/actual")
add_executable(desktop_ui_golden_test
  attachment_font_test.cc gpu_test.cc caption_golden_test.cc dash_stpp_window_test.cc
  presenter_window_test.cc window_test.cc
  "${PROJECT_SOURCE_DIR}/test/penumbra_desktop/offscreen_presenter.cc")
target_include_directories(desktop_ui_golden_test PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}"
  "${PROJECT_SOURCE_DIR}/test/umbra/ui"
  "${PROJECT_SOURCE_DIR}/test/penumbra_desktop")
target_compile_definitions(desktop_ui_golden_test PRIVATE
  LUX_UI_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
  LUX_UI_CAPTION_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/captions"
  LUX_UI_FONT_COLLECTION="${PROJECT_SOURCE_DIR}/test/fuzz/caption_font_fuzzer/corpus/mixed_collection"
  LUX_UI_ACTUAL_DIR="${CMAKE_CURRENT_BINARY_DIR}/actual")
target_link_libraries(desktop_ui_golden_test PRIVATE
  lux::desktop_ui umbra::observability umbra::pipeline umbra::text
  umbra::ui_test_support lux_test::fake_port lux_test::player_fixture
  GTest::gtest_main ZLIB::ZLIB)
if(APPLE)
  target_link_libraries(desktop_ui_golden_test PRIVATE
    "-framework CoreFoundation" "-framework MediaAccessibility")
endif()
lux_target_options(desktop_ui_golden_test)
set(_golden_properties LABELS golden)
if(LUX_SANITIZER STREQUAL "thread")
  list(APPEND _golden_properties ENVIRONMENT_MODIFICATION
    "TSAN_OPTIONS=string_append::suppressions=${PROJECT_SOURCE_DIR}/test/sanitizers/tsan.supp")
elseif(LUX_SANITIZER STREQUAL "address" AND
    CMAKE_SYSTEM_NAME STREQUAL "Linux" AND DEFINED ENV{LUX_LAVAPIPE_LIBRARY})
  list(APPEND _golden_properties ENVIRONMENT_MODIFICATION
    "LD_PRELOAD=path_list_prepend:$ENV{LUX_LAVAPIPE_LIBRARY}")
endif()
gtest_discover_tests(desktop_ui_golden_test
  TEST_PREFIX "desktop_ui_golden_test."
  TEST_FILTER "-*Window*"
  DISCOVERY_TIMEOUT 60
  PROPERTIES ${_golden_properties})
gtest_discover_tests(desktop_ui_golden_test
  TEST_PREFIX "desktop_ui_golden_test."
  TEST_FILTER "*Window*-DashStppWindowConformance.*"
  DISCOVERY_TIMEOUT 60
  PROPERTIES ${_golden_properties} RESOURCE_LOCK lux_display_link_window)

add_test(NAME desktop_ui_literal_lint
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/ui/check_literals.py")
add_test(NAME desktop_ui_literal_lint.unit
  COMMAND "${Python3_EXECUTABLE}"
    "${PROJECT_SOURCE_DIR}/tools/ui/test_check_literals.py")
