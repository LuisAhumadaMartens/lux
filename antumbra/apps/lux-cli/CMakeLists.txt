set(_settings_index "${PROJECT_SOURCE_DIR}/docs/reference/settings/index.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_settings_index}")
file(READ "${_settings_index}" LUX_CLI_SETTINGS_DATA)
if(LUX_CLI_SETTINGS_DATA MATCHES "\\)luxsettings\"")
  message(FATAL_ERROR "Settings index contains the C++ raw string delimiter")
endif()
configure_file(settings_index.h.in settings_index.h @ONLY)

add_library(lux_cli_scenario STATIC scenario.cc)
target_include_directories(lux_cli_scenario PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(lux_cli_scenario PRIVATE absl::strings)
lux_target_options(lux_cli_scenario)

add_executable(lux-cli main.cc args.cc)
target_include_directories(lux-cli PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(lux-cli PRIVATE lux::player lux_cli_scenario)
if(LUX_BUILD_UI)
  target_link_libraries(lux-cli PRIVATE lux::desktop_ui)
  target_compile_definitions(lux-cli PRIVATE LUX_CLI_DESKTOP_UI=1)
endif()
lux_target_options(lux-cli)
