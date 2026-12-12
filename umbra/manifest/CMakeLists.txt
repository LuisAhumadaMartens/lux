add_library(umbra_manifest STATIC
  dash_live.cc
  dash_mpd_parser.cc
  hls_live.cc
  ids.cc
  hls_parser.cc
  hls_refresh.cc
  manifest_error.cc
  presentation.cc
  refresh.cc
  segment_index.cc
  url_template.cc
  validate.cc)
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set_property(SOURCE hls_parser.cc APPEND PROPERTY
    COMPILE_OPTIONS "$<$<CONFIG:Release>:-Oz>")
endif()
add_library(umbra::manifest ALIAS umbra_manifest)
set_target_properties(umbra_manifest PROPERTIES EXPORT_NAME "umbra::manifest")
target_include_directories(umbra_manifest PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(umbra_manifest
  PUBLIC
    umbra::base
    umbra::codec
    penumbra::interface
    "$<BUILD_INTERFACE:absl::time>"
    "$<BUILD_INTERFACE:absl::status>"
    "$<BUILD_INTERFACE:absl::statusor>"
  PRIVATE umbra::observability umbra::source absl::cord absl::strings)
lux_target_options(umbra_manifest)
lux_disable_exceptions(umbra_manifest)
install(TARGETS umbra_manifest EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
