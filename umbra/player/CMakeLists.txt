add_library(umbra_player STATIC
  can_play_type.cc
  ass_parser.cc
  ../text/cea_decoder.cc
  language_preferences.cc
  media_error.cc
  player.cc
  player_default.cc
  source_router.cc
  srt_parser.cc
  ../text/ttml_parser.cc
  text_track_routing.cc
  text_track.cc
  webvtt.cc
  time_ranges.cc)
add_library(umbra::player ALIAS umbra_player)
set_target_properties(umbra_player PROPERTIES EXPORT_NAME "umbra::player")
target_include_directories(umbra_player PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_include_directories(umbra_player PRIVATE
  "${PROJECT_SOURCE_DIR}/umbra/text/internal_include")
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(_lux_settings_platform 8)
  set_source_files_properties(../text/ttml_parser.cc text_track_routing.cc webvtt.cc PROPERTIES
    COMPILE_OPTIONS "$<$<CONFIG:Release>:-Oz>")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Android")
  set(_lux_settings_platform 3)
elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(_lux_settings_platform 5)
elseif(CMAKE_SYSTEM_NAME STREQUAL "tvOS")
  set(_lux_settings_platform 7)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  set(_lux_settings_platform 2)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set(_lux_settings_platform 1)
else()
  set(_lux_settings_platform 0)
endif()
target_compile_definitions(umbra_player PRIVATE
  LUX_SETTINGS_PLATFORM=${_lux_settings_platform})
target_link_libraries(umbra_player
  PUBLIC
    umbra::base
    penumbra::interface
  PRIVATE
    umbra::abr
    umbra::observability
    umbra::settings
    umbra::pipeline
    umbra::source
    umbra::manifest
    umbra::fetch
    umbra::codec
    umbra::observability
    SheenBidi::SheenBidi
    absl::status
    absl::statusor
    absl::strings
    absl::str_format
    absl::time)
if(LUX_PORT STREQUAL "desktop")
  target_compile_definitions(umbra_player PRIVATE LUX_DEFAULT_DESKTOP_PORT=1)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  target_compile_definitions(umbra_player PRIVATE LUX_DEFAULT_WEB_PORT=1)
endif()
lux_target_options(umbra_player)
lux_disable_exceptions(umbra_player)
install(TARGETS umbra_player EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
