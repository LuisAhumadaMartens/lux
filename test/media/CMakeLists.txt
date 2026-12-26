add_library(lux_media_scene STATIC
  "${PROJECT_SOURCE_DIR}/tools/media/scene.cc")
target_include_directories(lux_media_scene PUBLIC
  "${PROJECT_SOURCE_DIR}/tools/media")
target_link_libraries(lux_media_scene PUBLIC Threads::Threads)
lux_target_options(lux_media_scene)

add_executable(lux_render_clip
  "${PROJECT_SOURCE_DIR}/tools/media/render_clip.cc")
target_link_libraries(lux_render_clip PRIVATE lux_media_scene)
lux_target_options(lux_render_clip)

add_executable(lux_media_scene_test scene_test.cc)
target_link_libraries(lux_media_scene_test PRIVATE
  lux_media_scene GTest::gtest_main)
lux_target_options(lux_media_scene_test)
gtest_discover_tests(lux_media_scene_test TEST_PREFIX "lux_media_scene_test.")

lux_add_test(NAME lux_media_tools_unit
  COMMAND "${Python3_EXECUTABLE}" -B -m unittest discover
    -s "${PROJECT_SOURCE_DIR}/tools/media" -p "test_*.py"
  LABELS unit
  PROPERTIES TIMEOUT 300)
