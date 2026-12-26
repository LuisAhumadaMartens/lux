set(LUX_THEME_CONTRACT_FILE
  "${PROJECT_SOURCE_DIR}/design/contract/contract.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${LUX_THEME_CONTRACT_FILE}")
file(READ "${LUX_THEME_CONTRACT_FILE}" LUX_THEME_CONTRACT_HEX HEX)
string(LENGTH "${LUX_THEME_CONTRACT_HEX}" LUX_THEME_CONTRACT_HEX_LENGTH)
math(EXPR LUX_THEME_CONTRACT_SIZE "${LUX_THEME_CONTRACT_HEX_LENGTH} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," LUX_THEME_CONTRACT_BYTES
  "${LUX_THEME_CONTRACT_HEX}")
configure_file(contract_json.cc.in
  "${CMAKE_CURRENT_BINARY_DIR}/contract_json.cc" @ONLY)

set(LUX_THEME_ICONS_FILE "${PROJECT_SOURCE_DIR}/design/icons/icons.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${LUX_THEME_ICONS_FILE}")
file(READ "${LUX_THEME_ICONS_FILE}" LUX_THEME_ICONS_HEX HEX)
string(LENGTH "${LUX_THEME_ICONS_HEX}" LUX_THEME_ICONS_HEX_LENGTH)
math(EXPR LUX_THEME_ICONS_SIZE "${LUX_THEME_ICONS_HEX_LENGTH} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," LUX_THEME_ICONS_BYTES
  "${LUX_THEME_ICONS_HEX}")
configure_file(default_icons_json.cc.in
  "${CMAKE_CURRENT_BINARY_DIR}/default_icons_json.cc" @ONLY)

add_library(umbra_theme_runtime STATIC
  animation_easing.cc
  colour.cc
  compiled.cc
  diagnostics.cc
  embedded_store.cc
  feed.cc
  layout_model.cc
  library.cc
  options.cc
  section_decode.cc
  token_value.cc
  video_filter.cc
  video_filter_resolve.cc)
add_library(umbra::theme_runtime ALIAS umbra_theme_runtime)
set_target_properties(umbra_theme_runtime PROPERTIES
  EXPORT_NAME "umbra::theme_runtime")
target_include_directories(umbra_theme_runtime PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(umbra_theme_runtime
  PUBLIC
    umbra::base
    penumbra::interface
    "$<BUILD_INTERFACE:absl::statusor>"
  PRIVATE
    absl::strings)
lux_target_options(umbra_theme_runtime)
lux_disable_exceptions(umbra_theme_runtime)
install(TARGETS umbra_theme_runtime EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")

add_library(umbra_theme_icons STATIC
  "${CMAKE_CURRENT_BINARY_DIR}/default_icons_json.cc"
  default_icons.cc
  raster.cc
  raster_flatten.cc
  raster_paint.cc
  raster_scan.cc
  raster_stroke.cc
  svg_attributes.cc
  svg_icon.cc
  svg_path.cc
  svg_shape.cc)
add_library(umbra::theme_icons ALIAS umbra_theme_icons)
set_target_properties(umbra_theme_icons PROPERTIES
  EXPORT_NAME "umbra::theme_icons")
target_include_directories(umbra_theme_icons PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(umbra_theme_icons
  PUBLIC
    umbra::base
    "$<BUILD_INTERFACE:absl::status>"
    "$<BUILD_INTERFACE:absl::statusor>"
  PRIVATE
    absl::strings)
lux_target_options(umbra_theme_icons)
lux_disable_exceptions(umbra_theme_icons)
install(TARGETS umbra_theme_icons EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")

add_library(umbra_theme STATIC
  "${CMAKE_CURRENT_BINARY_DIR}/contract_json.cc"
  animation_resolve.cc
  bundle.cc
  check.cc
  compiler.cc
  contract.cc
  contrast.cc
  folder.cc
  icon_resolve.cc
  layout.cc
  font_order.cc
  font_sfnt.cc
  font_spdx.cc
  manifest.cc
  manifest_animation.cc
  manifest_animation_assets.cc
  manifest_fonts.cc
  manifest_filters.cc
  manifest_layout.cc
  manifest_tokens.cc
  projection.cc
  registry.cc
  resolver.cc
  runtime_loader.cc
  runtime_store.cc
  semantic_version.cc
  surface_resolve.cc
  svg_writer.cc
  theme_files.cc
  theme_fonts.cc)
add_library(umbra::theme ALIAS umbra_theme)
set_target_properties(umbra_theme PROPERTIES EXPORT_NAME "umbra::theme")
target_link_libraries(umbra_theme
  PUBLIC
    umbra::theme_runtime
    umbra::theme_icons
    penumbra::interface
    "$<BUILD_INTERFACE:absl::status>"
    "$<BUILD_INTERFACE:absl::statusor>"
  PRIVATE
    absl::strings)
lux_target_options(umbra_theme)
lux_disable_exceptions(umbra_theme)
if(TARGET ots::ots)
  add_library(umbra_theme_font_sanitiser STATIC font_sanitiser.cc)
  add_library(umbra::theme_font_sanitiser ALIAS umbra_theme_font_sanitiser)
  target_link_libraries(umbra_theme_font_sanitiser
    PUBLIC
      umbra::theme
    PRIVATE
      ots::ots
      absl::strings)
  lux_target_options(umbra_theme_font_sanitiser)
  lux_disable_exceptions(umbra_theme_font_sanitiser)
  set_source_files_properties(font_sanitiser.cc PROPERTIES
    COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Wno-array-bounds>")
endif()

if(LUX_THEME_RUNTIME_LOADER)
  install(TARGETS umbra_theme EXPORT LuxTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
else()
  set_target_properties(umbra_theme PROPERTIES EXCLUDE_FROM_ALL ON)
endif()

if(LUX_BUILD_UI)
  lux_embed_themes(umbra_embedded_themes FOLDERS ${LUX_THEME_FOLDERS})
  set_target_properties(umbra_embedded_themes PROPERTIES
    EXPORT_NAME "umbra::embedded_themes")
  add_library(umbra::embedded_themes ALIAS umbra_embedded_themes)
  install(TARGETS umbra_embedded_themes EXPORT LuxTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endif()
