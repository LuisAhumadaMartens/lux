find_package(SDL3 CONFIG REQUIRED)
find_package(Freetype REQUIRED)
find_package(harfbuzz CONFIG REQUIRED)
include("${PROJECT_SOURCE_DIR}/cmake/LuxEmbedBlob.cmake")

set(_font_source "${CMAKE_CURRENT_BINARY_DIR}/embedded_font.cc")
lux_embed_blob("${_font_source}" "lux/desktop_ui/embedded_font.h"
  "lux::desktop_ui" EmbeddedFontData
  "${CMAKE_CURRENT_SOURCE_DIR}/fonts/Inter-Regular.ttf")

set(_icon_source "${CMAKE_CURRENT_BINARY_DIR}/embedded_icons.cc")
lux_embed_blob("${_icon_source}" "lux/desktop_ui/embedded_icons.h"
  "lux::desktop_ui" EmbeddedIconsData
  "${CMAKE_CURRENT_SOURCE_DIR}/generated/icon_atlas.bin")

add_library(antumbra_desktop_ui STATIC
  animation.cc
  caption_fonts.cc
  compose.cc
  desktop_ui.cc
  desktop_window.cc
  draw_list.cc
  font_face.cc
  font_memory.cc
  glyph_atlas.cc
  icons.cc
  input_translator.cc
  layout.cc
  menu_layout.cc
  menu_paint.cc
  overlay_builder.cc
  strings.cc
  style.cc
  text_shaper.cc
  text_wrap.cc
  "${_font_source}"
  "${_icon_source}")
add_library(lux::desktop_ui ALIAS antumbra_desktop_ui)
set_target_properties(antumbra_desktop_ui PROPERTIES
  EXPORT_NAME "lux::desktop_ui")
target_include_directories(antumbra_desktop_ui PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(antumbra_desktop_ui
  PUBLIC
    lux::design_tokens
    umbra::player
    umbra::ui
    umbra::player_ui
    penumbra::desktop_port
    SDL3::SDL3
    absl::status
    absl::statusor
  PRIVATE
    umbra::base
    umbra::caption_layout
    umbra::caption_preferences
    umbra::settings
    umbra::observability
    Freetype::Freetype
    harfbuzz::harfbuzz
    absl::strings)
lux_target_options(antumbra_desktop_ui)
install(TARGETS antumbra_desktop_ui EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
