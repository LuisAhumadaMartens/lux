configure_file(
  "${PROJECT_SOURCE_DIR}/docs/reference/settings/index.json"
  "${CMAKE_CURRENT_BINARY_DIR}/settings-index.json" COPYONLY)

add_executable(lux-cli main.cc args.cc)
target_include_directories(lux-cli PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_definitions(lux-cli PRIVATE
  LUX_CLI_SETTINGS_INDEX="${CMAKE_CURRENT_BINARY_DIR}/settings-index.json")
target_link_libraries(lux-cli PRIVATE lux::player absl::strings)
if(LUX_BUILD_UI)
  target_link_libraries(lux-cli PRIVATE lux::desktop_ui)
  target_compile_definitions(lux-cli PRIVATE LUX_CLI_DESKTOP_UI=1)
endif()
lux_target_options(lux-cli)
